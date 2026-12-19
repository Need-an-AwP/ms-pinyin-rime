# ms-pinyin-rime

在保留 **Windows 11 原生微软拼音外观与系统级兼容性** 的前提下，通过两个轻量级 Windhawk Mod 将其底层输入引擎替换为 **Rime（`librime` + 雾凇拼音 `rime-ice` 词库）**。

## 特性

- **原生体验**：直接使用 Windows 11 原生候选窗、焦点跟随与上屏体验，无需第三方前端皮肤。
- **进程隔离与自动降级**：Rime 引擎运行在 Windhawk 托管的独立隔离进程中，即使引擎崩溃或重新部署词库，也不会拖垮系统输入法；通信超时自动静默降级回原生微软拼音。
- **绿色单目录聚合**：所有 `librime` 二进制、词库、配置、编译缓存与用户词频全部收口在 `rime-runtime/` 目录，不污染 `Program Files` 与 `%APPDATA%`。
- **零上游 Fork 维护**：仓库仅跟踪极简 `*.custom.yaml` 补丁，上游 `librime` 与 `rime-ice` 通过脚本一键拉取和更新。

## 目录结构

```text
ms-pinyin-rime/
├── mods/
│   ├── ms-pinyin-rime.wh.cpp         # 前端外壳 Mod（接管微软拼音输入与原生候选窗）
│   └── ms-pinyin-rime-bridge.wh.cpp  # 后端桥接 Tool Mod（独立进程托管 librime）
├── scripts/
│   └── setup-rime-runtime.ps1        # 一键拉取 librime + 雾凇词库并离线部署
└── rime-runtime/
    └── data/
        ├── default.custom.yaml       # 全局覆盖补丁（Git 跟踪）
        └── rime_ice.custom.yaml      # 雾凇方案覆盖补丁（Git 跟踪）
```

## 快速开始

### 1. 准备运行时与词库

在仓库根目录执行 PowerShell 脚本，自动下载 `librime` 与裁剪版 `rime-ice` 并完成词库部署：

```powershell
.\scripts\setup-rime-runtime.ps1
```

> 后续想更新雾凇词库时再次运行即可（可加 `-SkipBinaries` 跳过重新下载 DLL）；脚本不会覆盖你的 `*.custom.yaml` 补丁与 `*.userdb` 用户词频。

### 2. 在 Windhawk 中安装两个 Mod

1. **安装后端 Mod**：在 Windhawk 新建 Mod，复制 [ms-pinyin-rime-bridge.wh.cpp](file:///c:/Users/17904/Desktop/ms-pinyin-rime/mods/ms-pinyin-rime-bridge.wh.cpp) 的全部内容并编译启用；在 Mod **Settings** 中确认 `rimeDir` 指向本仓库的 `rime-runtime` 路径。
2. **安装前端 Mod**：在 Windhawk 新建 Mod，复制 [ms-pinyin-rime.wh.cpp](file:///c:/Users/17904/Desktop/ms-pinyin-rime/mods/ms-pinyin-rime.wh.cpp) 的全部内容并编译启用。
3. **重启系统输入服务**：在任务管理器中结束 **`CTF 加载程序`（`ctfmon.exe`）**，等待系统自动重启完成注入。

### 3. 日常使用与排障

- **暂停/恢复**：在前端 Mod 的 Windhawk Settings 中关闭 `enabled` 即可立即切回原生微软拼音，无需重启。
- **重新部署词库**：修改 `rime-runtime/data/` 中的配置后，在后端 Mod 的 Settings 中修改 `deployTrigger` 为任意不同的数字并保存即可触发重新部署（或直接重新运行 `setup-rime-runtime.ps1`）。
- **查看日志**：在 Windhawk 对应 Mod 页面打开 **Log output**（或使用 DbgView）即可查看加载与运行状态。

## 致谢

- [Windhawk](https://windhawk.net/)
- [librime](https://github.com/rime/librime)
- [rime-ice（雾凇拼音）](https://github.com/iDvel/rime-ice)
