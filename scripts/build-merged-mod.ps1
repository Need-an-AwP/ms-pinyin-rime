<#
.SYNOPSIS
    将前端 Mod (mods/ms-pinyin-rime.wh.cpp) 与后端 Tool Mod (mods/ms-pinyin-rime-bridge.wh.cpp)
    自动合并为单个可上架 Windhawk 商店的 Mod 文件 (dist/ms-pinyin-rime.wh.cpp)。

.DESCRIPTION
    - 生成独立的 ==WindhawkMod==、==WindhawkModReadme== 与合并去重后的 ==WindhawkModSettings==
    - 自动提取并去重 #include
    - 将前端与后端实现分别隔离在 namespace FrontendMod / namespace BridgeMod 中，避免任何符号冲突
    - 在顶层 Wh_ModInit / Wh_ModAfterInit / Wh_ModSettingsChanged / Wh_ModUninit 按进程名自动分流
      (ctfmon.exe -> FrontendMod，windhawk.exe -> BridgeMod)

.EXAMPLE
    .\scripts\build-merged-mod.ps1
    .\scripts\build-merged-mod.ps1 -OutPath .\dist\ms-pinyin-rime.wh.cpp
#>

[CmdletBinding()]
param(
    [string]$OutPath = ""
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$FrontendPath = Join-Path $RepoRoot "mods\ms-pinyin-rime.wh.cpp"
$BridgePath = Join-Path $RepoRoot "mods\ms-pinyin-rime-bridge.wh.cpp"
if ([string]::IsNullOrWhiteSpace($OutPath)) {
    $OutPath = Join-Path $RepoRoot "dist\ms-pinyin-rime.wh.cpp"
}

if (-not (Test-Path $FrontendPath)) {
    throw "Frontend mod not found: $FrontendPath"
}
if (-not (Test-Path $BridgePath)) {
    throw "Bridge mod not found: $BridgePath"
}

function Split-ModSource {
    param([string]$Text)

    $marker = "// ==/WindhawkModSettings=="
    $idx = $Text.IndexOf($marker)
    if ($idx -lt 0) {
        throw "Could not find '$marker' in mod source."
    }
    $afterHeader = $Text.Substring($idx + $marker.Length)

    $includes = New-Object System.Collections.Generic.List[string]
    $bodyLines = New-Object System.Collections.Generic.List[string]
    $inIncludeHeader = $true

    foreach ($rawLine in ($afterHeader -split "`r?`n")) {
        $trimmed = $rawLine.Trim()
        if ($inIncludeHeader) {
            if ($trimmed -eq "") {
                continue
            }
            if ($trimmed.StartsWith("#include ")) {
                $includes.Add($trimmed)
                continue
            }
            $inIncludeHeader = $false
        }
        $bodyLines.Add($rawLine)
    }

    return [PSCustomObject]@{
        Includes = $includes
        Body     = ($bodyLines -join "`r`n").Trim()
    }
}

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$frontendText = [System.IO.File]::ReadAllText($FrontendPath, $utf8NoBom)
$bridgeText = [System.IO.File]::ReadAllText($BridgePath, $utf8NoBom)

$frontendParts = Split-ModSource -Text $frontendText
$bridgeParts = Split-ModSource -Text $bridgeText

# Split bridge extern "C" block (librime C API typedefs) to keep at file scope
$externEndMarker = "}  // extern `"C`""
$externEndIdx = $bridgeParts.Body.IndexOf($externEndMarker)
if ($externEndIdx -lt 0) {
    throw "Could not find '$externEndMarker' in bridge mod source."
}
$bridgeExternC = $bridgeParts.Body.Substring(0, $externEndIdx + $externEndMarker.Length).Trim()
$bridgeNamespaceBody = $bridgeParts.Body.Substring($externEndIdx + $externEndMarker.Length).Trim()

# Deduplicate includes while preserving a clean order
$includeOrder = New-Object System.Collections.Generic.List[string]
$includeSet = New-Object 'System.Collections.Generic.HashSet[string]'
foreach ($inc in @($frontendParts.Includes + $bridgeParts.Includes)) {
    if ($includeSet.Add($inc)) {
        $includeOrder.Add($inc)
    }
}

$mergedHeader = @'
// ==WindhawkMod==
// @id              ms-pinyin-rime
// @name:zh-CN      微软拼音替换 Rime & 雾凇词库引擎
// @name            Rime & rime-ice Engine in Microsoft Pinyin
// @description:zh-CN 接管 Win11 微软拼音原生外壳与候选窗，在独立隔离进程中运行 librime（默认自动配置雾凇词库 rime-ice），完全复用微软拼音原生设置与状态
// @description     Replace the Windows 11 Microsoft Pinyin engine with librime (rime-ice by default) while keeping the native UI, candidate window, and settings
// @version         0.1.0
// @author          Need-an-AwP
// @github          https://github.com/Need-an-AwP
// @homepage        https://github.com/Need-an-AwP/ms-pinyin-rime
// @include         ctfmon.exe
// @include         windhawk.exe
// @compilerOptions -luser32 -lshell32 -ladvapi32 -lole32 -lruntimeobject -lwindowsapp -luuid
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# 微软拼音替换 Rime & 雾凇词库引擎 (`ms-pinyin-rime`)

在不替换 Windows 11 微软拼音原生外观与候选窗的前提下，将底层拼音引擎无缝替换为 **librime（默认雾凇词库 `rime-ice`）**。

## 核心特性
- **双进程隔离 + 优雅降级（Fail-Open）**：
  - 仅在 `ctfmon.exe`（`InputService.dll`）中运行极薄前端壳子，负责按键截停、TSF3 预编辑/光标/上屏与原生候选窗渲染；
  - `librime` 引擎、词库部署、Lua 与 OpenCC 全部运行在独立的 `windhawk.exe -tool-mod` 隔离进程中，通过本机 Named Pipe（`\\.\pipe\ms-pinyin-rime`）通信；
  - 若后端正在部署、崩溃或响应超时（默认 `150ms`），自动静默降级回原生微软拼音，永不锁死键盘。
- **零重复设置，100% 复用微软拼音原生状态**：
  - 中英文模式、中英标点（`Ctrl+.`）、全角/半角（`Shift+Space`）、简繁体、每页候选词数、翻页键（`-`/`=`、`,`/`.`、`[`/`]`）、以词定字键与密码框/安全模式保护全部实时跟随 Windows 原生微软拼音状态与设置。
- **开箱即用 & 兼容自有 Rime 配置**：
  - 首次启用时自动从官方上游源下载并部署运行时与词库到 Windhawk 分配的 Mod 专属目录（卸载 Mod 时自动清理，不污染 `Program Files` 与 `%APPDATA%`）。
  - 老用户可直接在设置中将 `userDataDir` 指向自己的 Rime 配置目录（如 `%APPDATA%\Rime` 或自建 `rime-ice` 目录）无缝复用原有词库与用户词频。

## 使用方法
1. 安装并启用本 Mod 后，等待首次自动下载与部署完成（会弹出系统通知提示，期间键盘正常使用原生微软拼音）。
2. 在任务管理器中结束一次 **`CTF 加载程序`（`ctfmon.exe`）**（或注销重新登录）完成前端注入，切换到微软拼音中文模式即可直接体验。
3. 修改 Rime 配置或词库后，在 Windhawk 中**禁用再启用本 Mod** 即可自动增量部署生效（若配置存在语法或加载错误，会弹出系统错误通知）。

---

# Rime & rime-ice Engine in Microsoft Pinyin (`ms-pinyin-rime`)

Seamlessly replaces the underlying pinyin engine of Windows 11 Microsoft Pinyin with **librime** (using **rime-ice** by default) while keeping the native Windows 11 IME shell, candidate window, and system settings intact.

## Key Features
- **Dual-Process Isolation & Fail-Open Safety**:
  - Injects only a thin frontend shell into `ctfmon.exe` (`InputService.dll`) to intercept keystrokes, drive TSF3 preedit/cursor/commit, and render candidates through the native candidate window.
  - Runs `librime`, schema deployment, Lua scripts, and OpenCC inside an isolated `windhawk.exe -tool-mod` process communicating over a local Named Pipe (`\\.\pipe\ms-pinyin-rime`).
  - Automatically falls back to native Microsoft Pinyin if the backend is deploying, crashes, or exceeds the timeout (default `150ms`) so the keyboard is never locked.
- **100% Native Microsoft Pinyin Settings & State Reuse**:
  - Chinese/English mode, punctuation mode (`Ctrl+.`), full/half-width (`Shift+Space`), Simplified/Traditional mode, candidates per page, paging keys (`-`/`=`, `,`/`.`, `[`/`]`), character selection from phrase keys, and password/secure field protection all follow Windows native Microsoft Pinyin state in real time.
- **Out-of-the-Box & Existing Rime Config Compatible**:
  - On first enable, automatically downloads and deploys runtime & dictionary files from official upstream repositories into Windhawk's mod data directory (cleaned up on mod uninstall):
    - `https://github.com/rime/librime` (`1.18.0` prebuilt `rime.dll`)
    - `https://github.com/iDvel/rime-ice` (rime-ice dictionary & Lua scripts)
    - `https://github.com/BYVoid/OpenCC` (`s2t` conversion dictionaries)
  - Existing Rime users can point `userDataDir` to their own Rime directory (e.g. `%APPDATA%\Rime`) to reuse their schemas and user dictionaries directly.

## Usage
1. Install and enable this mod, then wait for the initial download and deployment notification (native Microsoft Pinyin continues to work during setup).
2. Restart **`CTF Loader` (`ctfmon.exe`)** once in Task Manager (or sign out and back in) to complete frontend injection, then switch to Microsoft Pinyin Chinese mode.
3. After editing Rime configs or dictionaries, disable and re-enable this mod in Windhawk to trigger incremental redeployment.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- enabled: true
  $name:zh-CN: 启用 Rime 接管
  $name: Enable Rime Takeover
  $description:zh-CN: 关闭后立即直通原生微软拼音，无需重启 ctfmon.exe
  $description: When disabled, passes through directly to native Microsoft Pinyin without restarting ctfmon.exe
- userDataDir: ""
  $name:zh-CN: Rime 用户数据目录 (留空使用内置雾凇词库)
  $name: Rime User Data Directory (leave empty for built-in rime-ice)
  $description:zh-CN: 留空自动使用 Mod 专属目录中的默认雾凇词库；老用户可直接填 %APPDATA%\Rime 或自己的 rime-ice 目录
  $description: Leave empty to use the built-in rime-ice dictionary in the mod data folder; existing users can point to %APPDATA%\Rime or a custom rime-ice folder
- sharedDataDir: ""
  $name:zh-CN: Rime 共享数据目录 (可选，留空同用户数据目录)
  $name: Rime Shared Data Directory (optional, defaults to user data dir)
  $description:zh-CN: 仅在使用小狼毫等 shared/user 分离目录时填写，单目录 rime-ice 保持留空即可
  $description: Only needed when using separate shared/user directories like Weasel; leave empty for single-directory rime-ice setups
- schemaId: rime_ice
  $name:zh-CN: 默认输入方案 ID
  $name: Default Schema ID
  $description:zh-CN: 例如 rime_ice（雾凇全拼）
  $description: For example, rime_ice
- autoUpdateRimeIce: false
  $name:zh-CN: 启动时检查雾凇词库更新
  $name: Check for rime-ice Updates on Startup
  $description:zh-CN: 仅使用默认内置词库时生效；后台按 commit 哈希校验并增量更新，保留用户词频与 custom_phrase.txt（仅记录日志，不弹窗）
  $description: Applies only to the built-in dictionary; checks commit hash in the background and updates incrementally while preserving user dictionaries and custom_phrase.txt
- showComments: true
  $name:zh-CN: 显示候选词附注 (Comment)
  $name: Show Candidate Comments
  $description:zh-CN: 若 Rime 候选带 comment（如错音错字提示、反查注音），拼接显示在候选文本后
  $description: Append Rime candidate comments (such as pronunciation hints or reverse lookup annotations) after the candidate text
- pipeTimeoutMs: 150
  $name:zh-CN: 后端通信超时阈值 (毫秒)
  $name: Backend Pipe Timeout (ms)
  $description:zh-CN: 超过该时间未收到后端响应时自动熔断并降级回原生微软拼音
  $description: Automatically falls back to native Microsoft Pinyin if the backend does not respond within this timeout
- logVerbose: false
  $name:zh-CN: 记录详细调试日志
  $name: Verbose Debug Logging
  $description:zh-CN: 调试用，日常使用建议关闭
  $description: For debugging only; recommended to keep disabled for daily use
*/
// ==/WindhawkModSettings==
'@

$dispatcherFooter = @'
// =============================================================================
// Unified Single-Mod Entrypoints (dispatch by host process name)
// =============================================================================

namespace {

enum class HostRole {
    None,
    FrontendCtfmon,
    BackendWindhawk,
};

HostRole g_hostRole = HostRole::None;

bool IsCurrentProcessName(const wchar_t* expectedExe) {
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (len == 0 || len >= ARRAYSIZE(path)) {
        return false;
    }
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* fslash = wcsrchr(path, L'/');
    const wchar_t* name = (slash > fslash) ? (slash + 1) : (fslash ? (fslash + 1) : path);
    return _wcsicmp(name, expectedExe) == 0;
}

}  // namespace

BOOL WhTool_ModInit() {
    return BridgeMod::WhTool_ModInit();
}

void WhTool_ModSettingsChanged() {
    BridgeMod::WhTool_ModSettingsChanged();
}

void WhTool_ModUninit() {
    BridgeMod::WhTool_ModUninit();
}

BOOL Wh_ModInit() {
    if (IsCurrentProcessName(L"ctfmon.exe")) {
        g_hostRole = HostRole::FrontendCtfmon;
        return FrontendMod::Wh_ModInit();
    }
    if (IsCurrentProcessName(L"windhawk.exe")) {
        g_hostRole = HostRole::BackendWindhawk;
        return BridgeMod::Wh_ModInit();
    }
    return FALSE;
}

void Wh_ModAfterInit() {
    if (g_hostRole == HostRole::BackendWindhawk) {
        BridgeMod::Wh_ModAfterInit();
    }
}

void Wh_ModSettingsChanged() {
    if (g_hostRole == HostRole::FrontendCtfmon) {
        FrontendMod::Wh_ModSettingsChanged();
    } else if (g_hostRole == HostRole::BackendWindhawk) {
        BridgeMod::Wh_ModSettingsChanged();
    }
}

void Wh_ModUninit() {
    if (g_hostRole == HostRole::FrontendCtfmon) {
        FrontendMod::Wh_ModUninit();
    } else if (g_hostRole == HostRole::BackendWindhawk) {
        BridgeMod::Wh_ModUninit();
    }
}
'@

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine($mergedHeader)
[void]$sb.AppendLine()
foreach ($inc in $includeOrder) {
    [void]$sb.AppendLine($inc)
}
[void]$sb.AppendLine()
[void]$sb.AppendLine("// =============================================================================")
[void]$sb.AppendLine("// AUTO-GENERATED MERGED MOD (scripts/build-merged-mod.ps1)")
[void]$sb.AppendLine("// Sources: mods/ms-pinyin-rime.wh.cpp + mods/ms-pinyin-rime-bridge.wh.cpp")
[void]$sb.AppendLine("// =============================================================================")
[void]$sb.AppendLine()
[void]$sb.AppendLine($bridgeExternC)
[void]$sb.AppendLine()
[void]$sb.AppendLine("namespace FrontendMod {")
[void]$sb.AppendLine()
[void]$sb.AppendLine($frontendParts.Body)
[void]$sb.AppendLine()
[void]$sb.AppendLine("}  // namespace FrontendMod")
[void]$sb.AppendLine()
[void]$sb.AppendLine("#undef IME_THISCALL")
[void]$sb.AppendLine("#undef THIS_DECL")
[void]$sb.AppendLine("#undef THIS_DECL_COMMA")
[void]$sb.AppendLine("#undef THIS_PASS")
[void]$sb.AppendLine("#undef THIS_PASS_COMMA")
[void]$sb.AppendLine()
[void]$sb.AppendLine("namespace BridgeMod {")
[void]$sb.AppendLine()
[void]$sb.AppendLine($bridgeNamespaceBody)
[void]$sb.AppendLine()
[void]$sb.AppendLine("}  // namespace BridgeMod")
[void]$sb.AppendLine()
[void]$sb.AppendLine($dispatcherFooter)

$outDir = Split-Path -Parent $OutPath
if (-not (Test-Path $outDir)) {
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}
[System.IO.File]::WriteAllText($OutPath, $sb.ToString(), $utf8NoBom)

$lineCount = ($sb.ToString() -split "`r?`n").Count
Write-Host "[OK] Generated merged mod: $OutPath ($lineCount lines)" -ForegroundColor Green
