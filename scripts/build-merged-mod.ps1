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

function Extract-SharedIpcBlock {
    param([string]$Body)
    $startMarker = "// ==SharedIpcProtocol=="
    $endMarker = "// ==/SharedIpcProtocol=="
    $sIdx = $Body.IndexOf($startMarker)
    $eIdx = $Body.IndexOf($endMarker)
    if ($sIdx -lt 0 -or $eIdx -lt 0 -or $eIdx -lt $sIdx) {
        throw "Could not find SharedIpcProtocol block."
    }
    $block = $Body.Substring($sIdx + $startMarker.Length, $eIdx - ($sIdx + $startMarker.Length)).Trim()
    $remaining = ($Body.Substring(0, $sIdx) + $Body.Substring($eIdx + $endMarker.Length)).Trim()
    return [PSCustomObject]@{
        Block     = $block
        Remaining = $remaining
    }
}

$frontendIpc = Extract-SharedIpcBlock -Body $frontendParts.Body
$sharedIpcBlock = $frontendIpc.Block
$frontendNamespaceBody = $frontendIpc.Remaining

# Split bridge extern "C" block (librime C API typedefs) to keep at file scope
$externEndMarker = "}  // extern `"C`""
$externEndIdx = $bridgeParts.Body.IndexOf($externEndMarker)
if ($externEndIdx -lt 0) {
    throw "Could not find '$externEndMarker' in bridge mod source."
}
$bridgeExternC = $bridgeParts.Body.Substring(0, $externEndIdx + $externEndMarker.Length).Trim()
$bridgeAfterExtern = $bridgeParts.Body.Substring($externEndIdx + $externEndMarker.Length).Trim()
$bridgeIpc = Extract-SharedIpcBlock -Body $bridgeAfterExtern
$bridgeNamespaceBody = $bridgeIpc.Remaining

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
// @compilerOptions -luser32 -lshell32 -ladvapi32 -lole32 -lbcrypt -lruntimeobject -lwindowsapp -luuid
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# 微软拼音替换 Rime & 雾凇词库引擎 (`ms-pinyin-rime`)

在不替换 Windows 11 微软拼音原生外观与候选窗的前提下，将底层拼音引擎无缝替换为 **librime（默认雾凇词库 `rime-ice`）**。

## 效果对比

原生微软拼音（输入 `zehhsigejuicuo`）：

![原生微软拼音候选效果](https://raw.githubusercontent.com/Need-an-AwP/ms-pinyin-rime/master/docs/ms-pinyin.png)

替换 Rime & 雾凇词库引擎后（同一原生候选窗）：

![替换 Rime 与雾凇词库后的候选效果](https://raw.githubusercontent.com/Need-an-AwP/ms-pinyin-rime/master/docs/ms-pinyin-rime.png)

## 核心特性
- **双进程隔离 + 优雅降级（Fail-Open）**：
  - 仅在 `ctfmon.exe`（`InputService.dll`）中运行极薄前端壳子，负责按键截停、TSF3 预编辑/光标/上屏与原生候选窗渲染；
  - `librime` 引擎、词库部署、Lua 与 OpenCC 全部运行在独立的 Windhawk Tool Mod 隔离进程中，通过仅限当前用户与当前会话访问的本机 Named Pipe（`\\.\pipe\ms-pinyin-rime-s<SessionId>`）通信；
  - 若后端正在部署、崩溃或响应超时（默认 `150ms`），自动静默降级回原生微软拼音，永不锁死键盘。
- **零重复设置，100% 复用微软拼音原生状态**：
  - 中英文模式、中英标点（`Ctrl+.`）、全角/半角（`Shift+Space`）、简繁体、每页候选词数、翻页键（`-`/`=`、`,`/`.`、`[`/`]`）、以词定字键与密码框/安全模式保护全部实时跟随 Windows 原生微软拼音状态与设置。
- **开箱即用 & 兼容自有 Rime 配置**：
  - 首次启用时自动下载并部署锁定版本的运行时与词库到 Windhawk 分配的 Mod 专属目录（按用户 SID 隔离数据与日志，卸载 Mod 时自动清理）。
  - 老用户可在设置中将 `userDataDir` 指向自有 Rime 目录（如 `%APPDATA%\Rime`）：编译产物（`staging_dir`）保留在 Mod 专属目录中，不会改写原目录的 `build\`；但 `librime` 仍会向 `userDataDir` 写入用户词典、`installation.yaml` 与 `user.yaml`，请勿与小狼毫（Weasel）同时运行。

## 网络访问与安全说明
- **启用 Mod 后会自动执行首次下载（无关闭开关）**，仅访问以下上游域名，所有首次下载文件均锁定固定版本并校验硬编码 SHA-256（`rime.dll` 在每次 `LoadLibraryW` 加载前也会再次校验 SHA-256）：
  - `github.com`：下载 `rime/librime`（`1.18.0` 预编译原生可执行 `rime.dll`）与锁定 commit 的 `iDvel/rime-ice`（含 `librime` 运行的词库、配置及 Lua 脚本）。
  - `raw.githubusercontent.com`：下载锁定 commit 的 `BYVoid/OpenCC` 简繁转换字典（`STPhrases.txt`、`STCharacters.txt`）。
- **可选词库自动更新（默认关闭）**：仅当手动开启 `autoUpdateRimeIce` 且使用默认内置词库时，后端会在每次启动时请求 `api.github.com` 检查 `iDvel/rime-ice` 新提交，并仅增量更新词库与 YAML 配置，**不会覆盖已锁定的 `lua/` 脚本**。

## 使用方法
1. 安装并启用本 Mod 后，等待首次自动下载与部署完成（通常需数秒至数十秒，若系统通知可用会弹出提示；期间键盘正常使用原生微软拼音）。
2. 在任务管理器中结束一次 **`CTF 加载程序`（`ctfmon.exe`）**（或注销重新登录）完成前端注入，切换到微软拼音中文模式即可直接体验。
3. 修改 Rime 配置或词库后，在 Windhawk 中**禁用再启用本 Mod** 即可自动增量部署生效。

---

# Rime & rime-ice Engine in Microsoft Pinyin (`ms-pinyin-rime`)

Seamlessly replaces the underlying pinyin engine of Windows 11 Microsoft Pinyin with **librime** (using **rime-ice** by default) while keeping the native Windows 11 IME shell, candidate window, and system settings intact.

## Comparison

Native Microsoft Pinyin (typing `zehhsigejuicuo`):

![Native Microsoft Pinyin candidates](https://raw.githubusercontent.com/Need-an-AwP/ms-pinyin-rime/master/docs/ms-pinyin.png)

With Rime & rime-ice engine in the same native candidate window:

![Rime and rime-ice candidates in native Windows 11 UI](https://raw.githubusercontent.com/Need-an-AwP/ms-pinyin-rime/master/docs/ms-pinyin-rime.png)

## Key Features
- **Dual-Process Isolation & Fail-Open Safety**:
  - Injects only a thin frontend shell into `ctfmon.exe` (`InputService.dll`) to intercept keystrokes, drive TSF3 preedit/cursor/commit, and render candidates through the native candidate window.
  - Runs `librime`, schema deployment, Lua scripts, and OpenCC inside an isolated Windhawk tool-mod process communicating over a per-session, current-user-only local Named Pipe (`\\.\pipe\ms-pinyin-rime-s<SessionId>`).
  - Automatically falls back to native Microsoft Pinyin if the backend is deploying, crashes, or exceeds the timeout (default `150ms`) so the keyboard is never locked.
- **100% Native Microsoft Pinyin Settings & State Reuse**:
  - Chinese/English mode, punctuation mode (`Ctrl+.`), full/half-width (`Shift+Space`), Simplified/Traditional mode, candidates per page, paging keys (`-`/`=`, `,`/`.`, `[`/`]`), character selection from phrase keys, and password/secure field protection all follow Windows native Microsoft Pinyin state in real time.
- **Out-of-the-Box & Existing Rime Config Compatible**:
  - On first enable, automatically downloads and deploys pinned runtime and dictionary files into Windhawk's mod storage directory (with per-user SID isolation for data, build staging, and logs; cleaned up on mod uninstall).
  - Existing Rime users can point `userDataDir` to their own Rime directory (e.g. `%APPDATA%\Rime`). Compiled artifacts (`staging_dir`) stay inside mod storage so the user's `build\` folder is untouched, though `librime` still writes user dictionaries, `installation.yaml`, and `user.yaml` to `userDataDir`. Do not run Weasel at the same time against the same folder.

## Network Access & Verification Disclosure
- **Automatic initial download on enable (no opt-out setting)**: downloads pinned, hardcoded SHA-256-verified assets from the following hosts (`rime.dll` is also SHA-256 verified before every `LoadLibraryW` call):
  - `github.com`: `rime/librime` (`1.18.0`, containing the native executable `rime.dll`) and a pinned commit of `iDvel/rime-ice` (containing dictionaries, YAML configs, and Lua scripts executed by `librime`).
  - `raw.githubusercontent.com`: a pinned commit of `BYVoid/OpenCC` (`STPhrases.txt` and `STCharacters.txt`).
- **Optional dictionary auto-update (off by default)**: only when `autoUpdateRimeIce` is explicitly enabled with the default data directory does the backend contact `api.github.com` on startup to check `iDvel/rime-ice` commits and download dictionary/YAML updates. All `lua/` scripts are stripped from updates so only the pinned, SHA-256-verified Lua scripts are executed.

## Usage
1. Install and enable this mod, then wait for the initial download and deployment to finish (typically a few seconds; native Microsoft Pinyin continues to work during setup).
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
  $description:zh-CN: 留空使用 Mod 专属目录中的默认雾凇词库；指向自有目录（如 %APPDATA%\Rime）时，build 产物隔离在 Mod 存储内，但仍会写入用户词典、installation.yaml 与 user.yaml，请勿与小狼毫同时运行
  $description: Leave empty to use the built-in rime-ice dictionary; when pointing to a custom folder (e.g. %APPDATA%\Rime), build staging stays in mod storage, but librime still writes user dictionaries, installation.yaml, and user.yaml—do not run Weasel concurrently
- sharedDataDir: ""
  $name:zh-CN: Rime 共享数据目录 (可选，留空同用户数据目录)
  $name: Rime Shared Data Directory (optional, defaults to user data dir)
  $description:zh-CN: 仅在使用小狼毫等 shared/user 分离目录时填写，单目录 rime-ice 保持留空即可
  $description: Only needed when using separate shared/user directories like Weasel; leave empty for single-directory rime-ice setups
- schemaId: rime_ice
  $name:zh-CN: 默认输入方案 ID
  $name: Default Schema ID
  $description:zh-CN: 须位于 default.custom.yaml 的 schema_list 中，例如 rime_ice（雾凇全拼）
  $description: Must be listed in schema_list (default.custom.yaml), for example rime_ice
- autoUpdateRimeIce: false
  $name:zh-CN: 启动时检查雾凇词库更新
  $name: Check for rime-ice Dictionary Updates on Startup
  $description:zh-CN: 默认关闭，仅内置词库生效；开启后启动时请求 api.github.com 增量更新词库与配置（不覆盖已锁定的 lua 脚本），保留用户词频与 custom_phrase.txt
  $description: Off by default, built-in data only; when enabled, contacts api.github.com on startup to update dictionaries and YAML configs (skipping lua scripts) while preserving user dictionaries and custom_phrase.txt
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
    g_hostRole = HostRole::BackendWindhawk;
    return BridgeMod::Wh_ModInit();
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

void Wh_ModBeforeUninit() {
    if (g_hostRole == HostRole::FrontendCtfmon) {
        FrontendMod::Wh_ModBeforeUninit();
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
[void]$sb.AppendLine($bridgeExternC)
[void]$sb.AppendLine()
[void]$sb.AppendLine($sharedIpcBlock)
[void]$sb.AppendLine()
[void]$sb.AppendLine("namespace FrontendMod {")
[void]$sb.AppendLine()
[void]$sb.AppendLine($frontendNamespaceBody)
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
