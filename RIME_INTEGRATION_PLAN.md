# `ms-pinyin-rime` 双 Windhawk Mod 架构规划（Tool Mod + 绿色单目录运行时）

本文档记录将 `librime`（雾凇词库 `rime-ice`）接入新版微软拼音（`ctfmon.exe` / `InputService.dll` / `ChxIME` / TSF3）外壳的极简方案。

前置探针 [ms-pinyin-rime-probe.wh.cpp](file:///c:/Users/17904/Desktop/ms-pinyin-rime/ms-pinyin-rime-probe.wh.cpp) 已实测验证**全部核心底层通道可用，且已确认可以完全绕过微软拼音原生引擎**：
- **按键截停**：`InputMethodHostTSF3::OnKeyDown` / `OnKeyUp` + `ICoreTextKeyEventArgs::put_Handled(1)`
- **独立驱动原生候选窗**：`CandidateClient::SubmitCandidateList` + `CandidateList` + `CandidateItem`（完全绕过微软拼音引擎）
- **预编辑与直接上屏**：`EditBufferClientTSF3::_StartComposition` → `_UpdateText` → `_CompleteComposition(0)`

---

## 一、总体架构：双 Windhawk Mod 解耦开发（后期可一键拼装单 Mod）

彻底取消独立的 `rime-bridge.exe`、取消 CMake/MSBuild 工程。开发期拆分为 **2 个职责独立的 Windhawk Mod**，改后端桥接逻辑重编译时**完全不惊动 `ctfmon.exe`**；后期若追求单文件安装，再通过简单拼装合并为单 Mod 即可：
- **`mods/ms-pinyin-rime.wh.cpp`**（`@include ctfmon.exe`）：前端薄外壳，负责按键截停、TSF3 预编辑/上屏、原生候选窗渲染与微软拼音原生状态同步。
- **`mods/ms-pinyin-rime-bridge.wh.cpp`**（`@include windhawk.exe`）：Windhawk Tool Mod，运行在 Windhawk 托管的隔离进程 `windhawk.exe -tool-mod` 中，承载 `librime` 引擎与 Named Pipe 服务端。

```mermaid
flowchart LR
    subgraph SYS["ctfmon.exe (InputService.dll)"]
        K["OnKeyDown / OnKeyUp<br/>OnFocus* / HandleEvent"]
        M["ms-pinyin-rime.wh.cpp<br/>[前端薄外壳 Mod]<br/>绕过微软引擎 / 超时自动降级"]
        EB["EditBufferClientTSF3<br/>_Start / _UpdateText / _Complete"]
        CC["CandidateClient<br/>SubmitCandidateList / Hide"]
        K --> M
        M --> EB
        M --> CC
    end

    subgraph TOOL["windhawk.exe -tool-mod (Windhawk 托管隔离进程)"]
        T["ms-pinyin-rime-bridge.wh.cpp<br/>[后端 Tool Mod]<br/>WhTool_ModInit()"]
        P["Named Pipe Server<br/>\\\\.\\pipe\\ms-pinyin-rime"]
        R["LoadLibraryW(rime.dll)<br/>librime 引擎"]
        T --> P
        P <--> R
    end

    subgraph DIR["单目录绿色运行时 (rime-runtime/)"]
        BIN["bin/x86 & x64/rime.dll"]
        DATA["data/ (精简雾凇词库 + 配置 + userdb)"]
        LOG["logs/"]
    end

    M <== "定长二进制帧协议<br/>(~0.1ms RTT)" ==> P
    R <--> DIR
```

### 为什么这是最优解？
1. **保留进程隔离，不搞炸系统输入法**：`rime.dll`、词库部署、Lua/OpenCC 全部运行在 Windhawk 托管的隔离进程 `windhawk.exe -tool-mod` 中。哪怕 Rime 崩溃、卡死或重新部署耗时数秒，`ctfmon.exe` 侧在超时（如 `150ms`）后自动 **Fail-Open 静默降级**回原生微软拼音，永不锁死键盘。
2. **开发调试极其丝滑**：拆成两个 Mod 后，调整 Rime 桥接、Pipe 协议或重新部署词库时，只需重编译 `ms-pinyin-rime-bridge.wh.cpp`，**无需反复重启 `ctfmon.exe`**；而前端稳定后几乎不动。
3. **零外部 `.exe` 与零重复设置入口**：不需要 CMake、不需要 MSBuild、不需要自己写托盘程序或管理开机自启。**除了重载/重新部署词库（及运行时目录路径）外，不在 Windhawk 中提供额外输入法设置入口**，中英切换、标点、简繁、翻页键与候选词数全部直接复用微软拼音原生设置与实时状态。
4. **文件极度聚合，告别散落污染**：不再依赖 `C:\Program Files\Rime` 或 `%APPDATA%\Rime`。所有 DLL、词库、配置、编译产物与用户词频全部收口在**单个绿色文件夹 `rime-runtime/`** 中，拷走即备份，删掉零残留。

---

## 二、目录结构规划（极简自包含）

```text
ms-pinyin-rime/
├── README.md                      # 项目说明
├── RIME_INTEGRATION_PLAN.md       # 本文档（双 Mod 架构与实施规划）
├── ms-pinyin-rime-probe.wh.cpp    # 底层符号探针（保留用于 Windows 更新排查）
├── ms-pinyin-rime.wh.cpp          # 前端 Mod（@include ctfmon.exe，极薄外壳）
├── ms-pinyin-rime-bridge.wh.cpp   # 后端 Tool Mod（@include windhawk.exe，Rime 宿主）
└── rime-runtime/                  # 【唯一运行时目录】所有 Rime 资产聚合于此
    ├── bin/                       # 官方预编译 librime x64 二进制（rime.dll 及其依赖）
    ├── data/                      # shared_data_dir 与 user_data_dir 合并指向此处
    │   ├── default.yaml           # 精简全局配置（关闭 Rime 侧 Shift 切中英与 F4 选单）
    │   ├── rime_ice.schema.yaml   # 雾凇方案（初期用 no_lua_schema，稳定后按需开 Lua）
    │   ├── rime_ice.dict.yaml     # 雾凇词库入口
    │   ├── melt_eng.*             # 英文混输方案与词库
    │   ├── custom_phrase.txt      # 自定义短语
    │   ├── cn_dicts/              # 8105 / base / ext / tencent（按需）/ others
    │   ├── en_dicts/              # en / en_ext / cn_en
    │   ├── opencc/                # emoji / s2t（按需）
    │   ├── lua/                   # 精选纯排序过滤器（按需启用）
    │   └── build/                 # librime 自动生成的编译缓存与 *.userdb
    └── logs/                      # librime 运行日志
```

> **如何做到完全不散落**：在初始化 `RimeTraits` 时，显式将 `shared_data_dir`、`user_data_dir` 均指向 `<rimeDir>\data`，`log_dir` 指向 `<rimeDir>\logs`，并从 `<rimeDir>\bin\rime.dll` 加载引擎（先调用 `SetDllDirectoryW(<rimeDir>\bin)` 确保依赖 DLL 同目录解析）。Mod 设置里只需填一个 `rimeDir` 路径（默认指向本仓库的 `rime-runtime`）。

---

## 三、双 Mod 职责划分与核心设计

### 1. 两个 Mod 的职责边界
- **`ms-pinyin-rime-bridge.wh.cpp`（`@include windhawk.exe`，Tool Mod）**：
  1. 走 Windhawk 官方 Tool Mod 模板逻辑（拉起/进入独立的 `windhawk.exe -tool-mod` 进程），执行 `WhTool_ModInit()`；
  2. 动态加载 `<rimeDir>\bin\rime.dll`（单文件内联精简版 `rime_api.h` 结构体声明，无外部头文件依赖）；
  3. 初始化 `librime`（`shared_data_dir = user_data_dir = <rimeDir>\data`）并维护 Session；
  4. 启动 Named Pipe 服务端线程 `\\.\pipe\ms-pinyin-rime`；
  5. 监听 `WhTool_ModSettingsChanged()`（支持在 Windhawk 设置里修改 `rimeDir` 或触发重新部署，无需写额外托盘程序）。
- **`ms-pinyin-rime.wh.cpp`（`@include ctfmon.exe`，前端薄外壳）**：
  1. 安装 `InputService.dll` Hook（`OnKeyDown`/`OnKeyUp`、`OnFocus*`、`EditBufferClientTSF3`、`CandidateClient`）；
  2. 通过 Named Pipe 客户端把按键/选词/清空请求转发给后端 Tool Mod，并按响应驱动 TSF3 预编辑与原生候选窗；
  3. 后端未启动或超时（`150ms`）时自动 Fail-Open 放行给原生微软拼音。

### 2. Named Pipe 跨进程权限与协议
- **权限（Security Descriptor）**：`ctfmon.exe` 通常运行在当前用户会话的 High IL / UIAccess，而 Tool Mod 运行在普通会话。服务端创建 Pipe 时显式配置 `SECURITY_ATTRIBUTES`，允许当前登录用户及 Authenticated Users 读写，防止 `ERROR_ACCESS_DENIED`。
- **通信格式**：定长二进制请求帧 + 4 字节小端长度头响应帧（UTF-8 字符串零转义开销，32/64 位 ABI 完全一致；单次 RTT `< 0.2ms`，客户端单次调用超时阈值 `150ms`，超时自动熔断降级并后台重连）。
- **指令集**（已全部实现）：
  - `Ping`：健康检查
  - `Key`：发送 `{ keysym, mask, vk }` → 返回 `{ flags, pageNo, pageSize, highlighted, caretPos, commit, preedit, candidates[] }`
  - `Select`：鼠标点选候选词（全局索引）
  - `Highlight`：同步原生候选窗高亮项
  - `LoadMore`：滚动/翻页时按需增量拉取更多候选词
  - `Clear`：焦点离开 / 组合终止 / 进入密码框时清空 Rime 预编辑状态
  - `SetPageSize`：同步每页候选词数到 Rime 编译后方案
  - `SyncOptions`：位掩码同步 `traditionalization`、`ascii_punct`、`full_shape`
  - `ChangePage`：直接调用 `librime` `change_page(session_id, backward)` 翻页（不依赖 Rime 按键绑定）
  - `SelectChar`：在后端直接基于 `get_context` / `get_input` / `get_caret_pos` / `set_input` 实现以词定字（不依赖 `select_character.lua` 或按键绑定）
  - `Deploy`：重新部署词库与配置

### 3. 微软拼音外壳接管规则（`ctfmon.exe` 侧）
- **Bypass 放行条件**（满足任一即放行给原生微软拼音）：
  - Mod 设置处于暂停/直通模式；
  - Tool Mod Pipe 未连接或触发超时熔断；
  - 密码/PIN 框（`ProcessorContext::IsPasswordInput() == S_OK`）；
  - 系统处于英文模式（非中文模式直接交由微软拼音/系统处理，避免双状态机撕裂）。
- **状态同步顺序**（每次收到后端响应后）：
  1. `commit` 非空 → `_StartComposition`（若无活跃组合）→ `_UpdateText(commit, L"")` → `_CompleteComposition(0)`；
  2. `preedit` 非空 → `_StartComposition`（若无活跃组合）→ `_UpdateText(preedit, L"")`（或分段下划线）；
  3. `preedit` 为空且无 `commit` → 若有活跃组合则清空并 `_CompleteComposition(0)`；
  4. `candidates` 非空 → `CreateCandidateList` 构造列表并 `SubmitCandidateList`，同步高亮项；
  5. `candidates` 为空 → `CandidateClient::Hide(0)`。

### 4. 原生微软拼音状态与设置复用（已全部实现，零重复设置入口）
**设计原则**：
- 除了「重载/重新部署词库」外，不在 Windhawk Mod 中提供额外或重复的输入法设置入口，也不手猜注册表枚举值；所有输入状态与按键偏好全部直接从 `ctfmon.exe`（`InputService.dll`）内部接口实时读取并同步给 Rime。
- **尽可能兼容原始 `rime-ice` / 用户自有 Rime 配置**：翻页与以词定字直接通过 IPC 行为接口驱动（`ChangePage` / `SelectChar`），不向用户配置注入额外按键映射。

| 状态 / 设置 | `InputService.dll` 内部来源（已验证） | 与 Rime 的同步方式 | 状态 |
| --- | --- | --- | --- |
| **修饰键状态** | `ICoreTextInputMethodContext::GetKeyState`（`vtbl[17]`，`+0x88`） | 替代在 `ctfmon.exe` 中失效的 Win32 `GetKeyState()`，正确放行 `Ctrl+.` 等组合键 | ✅ |
| **中英文模式** | `ProcessorContext::IsEnglishMode`（`vtbl[15]`，`+0x78`）<br>`SetConversionMode` bit 0 (`0x01`) / `ToggleInputMode` / `SetFocus` | 放行系统所有中英切换键，英文模式下前端直接 Bypass，与任务栏「中/英」图标 100% 对齐 | ✅ |
| **中英标点** | `ProcessorContext::IsChinesePunctuation`（`vtbl[17]`，`+0x88`）<br>`SetConversionMode` bit 7 (`0x80`) | 状态变化时通过 `SyncOptions` 同步 Rime 的 `ascii_punct` 开关 | ✅ |
| **全角 / 半角** | `ProcessorContext::IsFullShape`（`vtbl[16]`，`+0x80`）<br>`SetConversionMode` bit 3 (`0x08`) | 非组字态放行 `Shift+Space`，状态变化时通过 `SyncOptions` 同步 Rime 的 `full_shape` 开关 | ✅ |
| **简繁体状态** | `ImeSettingHelper::GetImeOutputCharset` / `SetImeOutputCharset`<br>`CImeConfigMgr::OnUpdate` / `ProcessorContext::RefreshImeSettings` | 捕获简繁状态与快捷键切换，通过 `SyncOptions` 同步 Rime 的 `traditionalization` 开关 | ✅ |
| **每页候选词数** | `ImeSettingHelper::GetCWCandidateCountSetting` | 通过 `SetPageSize` 同步给 Rime 候选页大小 | ✅ |
| **翻页按键** | `ImeSettingHelper::GetCWCandidateSwitchKeySetting`（nibble `0x0F00`/`0x00F0`/`0x000F` 为 `0` 启用） | 前端按原生设置裁决后直接发 `ReqOp::ChangePage`，不依赖 Rime 键绑定（优先级高于以词定字） | ✅ |
| **以词定字按键** | `ImeSettingHelper::GetImeSetting(0x15, ...)`（`0`=关、`1`=`-`/`=`、`2`=`[`/`]`） | 前端按原生设置裁决后直接发 `ReqOp::SelectChar`，不依赖 `select_character.lua` 或键绑定 | ✅ |
| **密码框 / 安全模式** | `ProcessorContext::IsPasswordInput`（`vtbl[12]`，`+0x60`）<br>`ProcessorContext::IsSecureMode`（`vtbl[21]`，`+0xa8`） | 命中时立即取消组合、清空 Rime 并 Bypass 放行给原生输入流程 | ✅ |

### 5. `rime-ice` 精简裁剪原则
- **保留核心**：`cn_dicts/`（8105/base/ext/others，按需开关 `tencent`）、`en_dicts/` + `melt_eng`、`speller/algebra`（超级简拼、v/u 容错、自动纠错）、`opencc/emoji`、`custom_phrase.txt`。
- **分阶段启用 Lua**：MVP 阶段优先采用 `rime-ice` 官方维护的 `others/no_lua_schema/`（0 Lua 依赖，最稳最快）；跑通后再按需引入 `reduce_english_filter`、`long_word_filter`、`pin_cand_filter`、`autocap_filter` 等纯排序过滤器。
- **彻底剔除冲突与无关项**：删除 `weasel.yaml`、`squirrel.yaml`、`t9.schema.yaml`、`Hamster`、`iRime`；在 `default.yaml` 中将 `ascii_composer` 的 `Shift_L/R` 设为 `noop`（中英切换统一由微软拼音管理），关闭 `switcher`（F4 选单）。

---

## 四、分阶段实施路线

### 阶段 1：准备绿色单目录 `rime-runtime/` ✅
1. 从官方 `rime/librime` Release 获取预编译 Windows x64/x86 `rime.dll`（及必要依赖），放入 `rime-runtime/bin/`。
2. 从 `iDvel/rime-ice` 部署完整雾凇词库与 Lua/OpenCC 资源到 `rime-runtime/data/`。
3. 确认 `rime.dll` 在单目录内可独立加载并完成部署（生成 `data/build/`）。

### 阶段 2：双 Mod MVP 全链路打通 ✅
1. 实现 `mods/ms-pinyin-rime-bridge.wh.cpp`（Tool Mod）：内联精简 `rime_api.h` 声明，动态加载 `rime.dll` 并启动 Named Pipe 服务端。
2. 实现 `mods/ms-pinyin-rime.wh.cpp`（前端 Mod）：按键截停（CoreText `GetKeyState` 修饰键判断）、TSF3 预编辑/光标/上屏同步、原生候选窗渲染与超时 Fail-Open 降级。

### 阶段 3：原生状态同步与无侵入兼容 ✅
1. 全部核心原生状态已同步完成：中英文模式、中英标点（`ascii_punct`）、全半角（`full_shape`）、简繁体（`traditionalization`）、候选词数（`page_size`）、密码框/安全模式保护。
2. 翻页与以词定字改为后端直接行为接口（`ChangePage` / `SelectChar`），前端按微软拼音原生设置裁决转发，彻底消除与用户 Rime 配置的按键冲突。

### 阶段 4：配置精简与重载体验打磨（进行中）
1. 精简 `rime-runtime/data/` 补丁：移除非必要覆盖项（如 `rime_ice.custom.yaml` 中的自定义 `pin_cand_filter`），尽量保持与上游/用户自有 Rime 配置一致。
2. 改善 Rime 配置重载与重新部署 UX：评估增量部署与文件监听/一键触发方案。
3. 视需要补充单文件合并分发脚本。

---

## 五、逆向与符号排查经验（`InputService.dll`）

本机已将 LLVM 工具链加入系统环境变量 `PATH`，可直接调用 `llvm-pdbutil` 与 `llvm-objdump`。配合 Windhawk 缓存的 `InputService.pdb`（`C:\ProgramData\Windhawk\Engine\Symbols\InputService.pdb\<GUID>\InputService.pdb`），排查 `InputService.dll` 符号、参数与虚表的标准流程如下：

| 步骤 | 工具 | 用途与示例 |
| --- | --- | --- |
| 1. 查符号与 RVA | `llvm-pdbutil` | `llvm-pdbutil dump -publics "<pdb>" \| Select-String "<关键词>"` — 定位修饰符号名及段偏移（`0001:<dec>`，加上 `ImageBase 0x180000000 + .text VA 0x1000` 即虚拟地址） |
| 2. 反汇编指令 | `llvm-objdump` | `llvm-objdump -d --start-address=<VA> --stop-address=<VA> "C:\Windows\System32\InputService.dll"` — 验证调用约定、参数顺序、结构体字段偏移与内部逻辑；`-h` / `-p` 可查看节头与 PE 信息 |
| 3. 还原符号名 | PowerShell + `dbghelp.dll` | 调用 `UnDecorateSymbolNameW` 将 MSVC 修饰名还原为完整声明，直接用于 `WindhawkUtils::HookSymbols` |
| 4. 解析虚表槽位 | Python (`struct.unpack_from`) | 根据 `??_7...` 符号地址直接读取 `InputService.dll` 的 `.rdata` 节，批量映射 COM 接口（如 `ICandidateUIHandler2`）的 vtable slot 对应的实现函数 |

> **小提示**：符号名过滤时留意 PDB 可能存在多个 GUID 目录（随 Windows 更新变化），实际排查前应先确认 `C:\Windows\System32\InputService.dll` 对应的当前 PDB 版本。
