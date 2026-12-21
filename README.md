# 微软拼音替换 Rime & 雾凇词库引擎 (`ms-pinyin-rime`)

在不替换 **Windows 11 微软拼音原生外观与候选窗** 的前提下，通过单个 Windhawk Mod 将其底层拼音引擎无缝替换为 **Rime（`librime` + 雾凇拼音 `rime-ice` 词库）**。

## 效果对比

原生微软拼音（输入 `zehhsigejuicuo`）：

![原生微软拼音候选效果](docs/ms-pinyin.png)

替换 Rime & 雾凇词库引擎后（同一原生候选窗）：

![替换 Rime 与雾凇词库后的候选效果](docs/ms-pinyin-rime.png)

## 核心特性

- **原生体验 & 100% 状态复用**：直接使用 Windows 11 原生候选窗、焦点跟随与上屏体验；中英文模式、中英标点（`Ctrl+.`）、全角/半角（`Shift+Space`）、简繁体、每页候选词数、翻页键（`-`/`=`、`,`/`.`、`[`/`]`）、以词定字键与密码框/安全模式保护全部实时跟随微软拼音原生设置。
- **双进程隔离 + 优雅降级（Fail-Open）**：
  - 仅在 `ctfmon.exe`（`InputService.dll`）中运行极薄前端壳子；
  - `librime` 引擎、词库部署、Lua 与 OpenCC 全部运行在独立的 Windhawk Tool Mod 隔离进程中，通过仅限当前用户与当前会话访问的本机 Named Pipe（`\\.\pipe\ms-pinyin-rime-s<SessionId>`）通信；
  - 后端部署中、崩溃或超时（默认 `150ms`）时自动静默降级回原生微软拼音，永不锁死键盘。
- **开箱即用 & SHA-256 校验**：首次启用自动从上游仓库下载锁定版本的 `librime 1.18.0`、`rime-ice` 与 `OpenCC` 字典并校验硬编码 SHA-256（每次加载 `rime.dll` 前亦会再次校验）；数据和日志按用户 SID 隔离在 Windhawk Mod 专属目录中，卸载 Mod 时自动清理。
- **兼容自有 Rime 配置**：可在设置中将 `userDataDir` 指向自有 Rime 目录（如 `%APPDATA%\Rime`）；编译产物（`staging_dir`）隔离在 Mod 专属目录中不改写原目录 `build\`（注意不要与小狼毫同时运行）。

## 快速开始

### 安装与使用

1. 在 Windhawk 中安装本 Mod（或新建 Mod 并粘贴构建产物 [dist/ms-pinyin-rime.wh.cpp](dist/ms-pinyin-rime.wh.cpp) 后编译启用）。
2. 等待首次自动下载与词库部署完成（通常数秒至数十秒，期间可正常使用原生微软拼音）。
3. 在任务管理器中结束一次 **`CTF 加载程序`（`ctfmon.exe`）**（或注销重新登录）完成前端注入，切换到微软拼音中文模式即可体验。

### 从源码构建单文件 Mod

源码按前后端拆分维护，修改后运行合并脚本生成单文件产物 `dist/ms-pinyin-rime.wh.cpp`：

```powershell
.\scripts\build-merged-mod.ps1
```

## 主要设置项

| 设置项 | 默认值 | 说明 |
| --- | --- | --- |
| `enabled` | `true` | 关闭后立即直通原生微软拼音，无需重启 `ctfmon.exe` |
| `userDataDir` | `""` | 留空使用内置雾凇词库；可指向自有 Rime 目录（如 `%APPDATA%\Rime`） |
| `sharedDataDir` | `""` | 共享数据目录（可选，留空同 `userDataDir`） |
| `schemaId` | `rime_ice` | 默认输入方案 ID（须位于 `default.custom.yaml` 的 `schema_list` 中） |
| `autoUpdateRimeIce` | `false` | 仅内置词库生效；开启后启动时增量更新雾凇词库与配置（不覆盖已锁定的 `lua/` 脚本） |
| `showComments` | `true` | 是否在候选文本后显示 Rime 附注（Comment） |
| `pipeTimeoutMs` | `150` | 后端通信超时阈值（毫秒），超时自动降级原生微软拼音 |
| `logVerbose` | `false` | 调试用详细日志，日常建议关闭 |

> 修改 Rime 配置或词库后，在 Windhawk 中**禁用再启用本 Mod** 即可自动增量重新部署。

## 目录结构

```text
ms-pinyin-rime/
├── mods/
│   ├── ms-pinyin-rime.wh.cpp         # 前端外壳源码（注入 ctfmon.exe）
│   └── ms-pinyin-rime-bridge.wh.cpp  # 后端 Tool Mod 源码（托管 librime）
├── scripts/
│   └── build-merged-mod.ps1          # 合并前后端生成单文件上架产物
├── dist/
│   └── ms-pinyin-rime.wh.cpp         # 合并后的单文件 Mod
└── docs/
    ├── ms-pinyin.png                 # 原生微软拼音对比截图
    └── ms-pinyin-rime.png            # 替换 Rime + 雾凇词库对比截图
```

## 致谢

- [Windhawk](https://windhawk.net/)
- [librime](https://github.com/rime/librime)
- [rime-ice（雾凇拼音）](https://github.com/iDvel/rime-ice)
- [OpenCC](https://github.com/BYVoid/OpenCC)
