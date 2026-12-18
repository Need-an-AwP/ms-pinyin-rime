# `ms-pinyin-rime` 接入 `librime` 架构规划

本文档记录将 `librime` 接入新版微软拼音（`ctfmon.exe` / `InputService.dll` / `ChxIME` / TSF3）外壳的完整工程方案。  
前置探针 [ms-pinyin-rime-probe.wh.cpp](file:///c:/Users/17904/Desktop/ms-pinyin-rime/ms-pinyin-rime-probe.wh.cpp) 已实测验证全部三条底层通道均可用：
- **按键截停**：`InputMethodHostTSF3::OnKeyDown` / `OnKeyUp` + `ICoreTextKeyEventArgs::put_Handled(1)`
- **原生候选窗渲染**：`CandidateClient::SubmitCandidateList` + `CandidateList` + `CandidateItem`
- **预编辑与直接上屏**：`EditBufferClientTSF3::_StartComposition` → `_UpdateText` → `_CompleteComposition(0)`

---

## 一、总体架构：进程外桥接（推荐）

采用 **Windhawk Mod（薄外壳） + 独立 `rime-bridge.exe`（Rime 引擎宿主）** 的双进程架构，通过本机 **Windows Named Pipe** 通信：

```mermaid
flowchart LR
    subgraph SYS["ctfmon.exe (InputService.dll)"]
        K["OnKeyDown / OnKeyUp<br/>OnFocus* / HandleEvent"]
        M["ms-pinyin-rime.wh.cpp<br/>(薄外壳 / 状态同步 / 优雅降级)"]
        EB["EditBufferClientTSF3<br/>_Start / _UpdateText / _Complete"]
        CC["CandidateClient<br/>SubmitCandidateList / Hide"]
        K --> M
        M --> EB
        M --> CC
    end

    subgraph USR["rime-bridge.exe (普通用户进程)"]
        P["Named Pipe Server<br/>\\\\.\\pipe\\ms-pinyin-rime-bridge"]
        R["librime (rime.dll)<br/>雾凇 / 万象 / Lua / OpenCC"]
        D["用户目录 (%APPDATA%\\Rime)<br/>配置与词库持久化"]
        P <--> R
        R <--> D
    end

    M <== "Length-Prefixed UTF-8 JSON<br/>(~0.1ms RTT)" ==> P
```

### 为什么不把 `librime.dll` 直接 `LoadLibrary` 进 `ctfmon.exe`？
1. **系统稳定性与故障隔离**：`ctfmon.exe` 是全局输入服务进程。若在进程内加载 `librime` + Lua 插件 + LevelDB/YAML，任何脚本异常、部署卡顿（重新构建词库往往耗时数秒）或内存问题都会直接卡死整个系统输入。进程外模式下，`rime-bridge.exe` 崩溃或未启动时，Mod 自动**静默降级（Fail-Open）**回原生微软拼音，永不锁死键盘。
2. **权限与文件访问**：`rime-bridge.exe` 运行在普通用户会话，可直接读写 `%APPDATA%\Rime`（无缝复用现有小狼毫/Weasel 方案与词库），并可附带托盘图标提供“重新部署 / 同步用户资料 / 切换方案”等操作。
3. **热更新与调试体验**：修改 Rime 桥接逻辑或切换 `rime.dll` 版本只需重启 `rime-bridge.exe`，无需频繁结束 `ctfmon.exe` 或重编译 Windhawk Mod。
4. **延迟可忽略**：Windows 本机 Named Pipe 单次往返约 `0.05 ~ 0.2 ms`，远低于人手击键间隔与 `librime` 查词耗时（`1 ~ 5 ms`）。

---

## 二、核心交互流程设计

### 1. 什么情况下放行给原生微软拼音（Bypass 规则）
在 `InputMethodHostTSF3::OnKeyDown` / `OnKeyUp` 入口，满足以下任一条件即**不拦截，直接放行原函数**：
- `rime-bridge.exe` 未连接或 Pipe 调用超时（例如超时阈值 `150ms`，自动熔断并异步重连）；
- 密码/PIN 框：`ProcessorContext::IsPasswordInput() == S_OK`（复用 `ms-pinyin-lock-cn` 已验证的符号）；
- 非中文模式（若未开启锁定中文且 `(conversionMode & 0x01) == 0`）；
- Mod 设置中处于暂停/直通模式。

### 2. 按键编码与修饰键映射（Windows VK → Rime X11 Keysym）
`librime` 的 `process_key(session_id, keycode, mask)` 使用 **X11 Keysym** 和 **Rime 修饰键掩码**：

| 来源 | 映射规则 |
| --- | --- |
| 修饰键 `mask` | `Shift = 1<<0`，`CapsLock = 1<<1`，`Ctrl = 1<<2`，`Alt = 1<<3`，`KeyUp = 1<<30` (`kReleaseMask`) |
| 字母与可打印符号 | 优先取 `ICoreTextKey::get_UnicodeString()` 的 ASCII 码点（`0x20..0x7E` 直接等于 X11 Keysym）；若 `Ctrl`/`Alt` 按下导致 Unicode 为空，按 `VK` 回退映射 |
| 常用功能键 | `VK_BACK`→`0xff08`，`VK_TAB`→`0xff09`，`VK_RETURN`→`0xff0d`，`VK_ESCAPE`→`0xff1b`，`VK_LEFT/UP/RIGHT/DOWN`→`0xff51..0xff54`，`VK_PRIOR/NEXT`→`0xff55/0xff56`，`VK_HOME/END`→`0xff50/0xff57`，`VK_DELETE`→`0xffff`，`VK_F1..F12`→`0xffbe..0xffc9` |
| 单按修饰键（如 `Shift`） | `VK_LSHIFT/RSHIFT`→`0xffe1/0xffe2`（需同时传递 `OnKeyDown` 和带 `kReleaseMask` 的 `OnKeyUp`，以便 Rime 处理 Shift 切换/上屏） |

**KeyDown / KeyUp 配对吞吐**：
- 若 `process_key` 返回 `handled == true`：在 `OnKeyDown` 中调用 `put_Handled(1)` 返回 `S_OK`，并记录该 `vk` 已消费；对应的 `OnKeyUp` 也必须调用 `put_Handled(1)` 防止孤立抬起事件泄漏给宿主应用。
- 若 `process_key` 返回 `handled == false`（如无预编辑时的方向键、回车、`Ctrl+C/V` 等）：原样放行（甚至不调用微软拼音，直接 `put_Handled(0)` 返回 `S_OK`，避免微软拼音暗中接管）。

### 3. Rime 状态同步回 TSF3 与原生候选窗
每次 `process_key`（或鼠标选词）后，`rime-bridge` 依次读取 `RimeCommit`、`RimeContext`、`RimeStatus` 并一次性打包返回给 Mod，Mod 按固定顺序执行 UI 同步：

1. **上屏（`commit` 非空）**
   - 检查 `[pEditBuf + 0x18]`（`ICoreTextComposition*`）：
     - 若已有活跃组合：直接 `_UpdateText(commit, L"")` → `_CompleteComposition(0)`；
     - 若无活跃组合：`_StartComposition()` → `_UpdateText(commit, L"")` → `_CompleteComposition(0)`。
2. **更新预编辑串（`preedit` 非空）**
   - 若 `[pEditBuf + 0x18] == nullptr`，先调用 `_StartComposition()`；
   - 调用 `_UpdateText(preedit_part1, preedit_part2)` 刷新输入框内的实时拼音/编码串（`part2` 非空时微软原生会自动加下划线样式，具体视觉效果在阶段 1 实测确认）。
3. **清空预编辑串（`preedit` 为空且无 `commit`，例如按 `Esc` 或退格删空）**
   - 若 `[pEditBuf + 0x18] != nullptr`，调用 `_UpdateText(L"", L"")` → `_CompleteComposition(0)` 关闭组合，避免残留空组合。
4. **刷新原生候选窗（`candidates` 非空）**
   - 调用 `CandidateList::CreateCandidateList(&pList)` 自主构造列表（完全不依赖微软拼音引擎）；
   - 遍历当前页候选词，通过 `CandidateItem::CreateCandidateItem` + `SetDisplayString` + `CandidateList::AddItem` 填入（若有 `comment` 提示，可拼接显示或测试 `SetCustomData` 副文本）；
   - 调用 `CandidateClient::SubmitCandidateList(pList, 0, pHandler)` 推送给 `TextInputHost.exe` 渲染；
   - 根据 `highlighted` 同步高亮项。
5. **隐藏候选窗（`candidates` 为空）**
   - 调用 `CandidateClient::Hide(0)`。

### 4. 焦点切换与鼠标点选
- **`OnFocusRemoved` / `OnCompositionTerminated`**：立即向 `rime-bridge` 发送 `CLEAR_COMPOSITION`（调用 `rime_api->clear_composition(session_id)`），清空缓存的 `EditBufferClientTSF3*`，并隐藏候选窗。
- **鼠标点选候选词（`CandidateClient::HandleEvent`）**：拦截 `HandleEvent`，解析 `tagCandidateEvent` 中的点击事件类型与候选索引，向 `rime-bridge` 发送 `SELECT_CANDIDATE(index)`（调用 `rime_api->select_candidate_on_current_page`），再走同一套状态同步逻辑上屏并刷新候选窗。

---

## 三、IPC 协议设计

- **管道名**：`\\.\pipe\ms-pinyin-rime-bridge`（单用户会话，消息/字节流模式，加 4 字节小端长度头 `uint32_t len`）。
- **编码**：UTF-8 JSON（单包通常 `< 1 KB`，调试直观、扩展零成本；后期如需极致压缩可无缝换为二进制结构体）。
- **请求示例**：
  ```json
  { "op": "key", "vk": 65, "keysym": 97, "mask": 0, "is_up": false }
  { "op": "select", "index": 2 }
  { "op": "clear" }
  { "op": "ping" }
  ```
- **响应示例**：
  ```json
  {
    "handled": true,
    "commit": "",
    "preedit": "ni hao",
    "caret": 6,
    "page_no": 0,
    "page_size": 5,
    "is_last_page": false,
    "highlighted": 0,
    "candidates": [
      { "text": "你好", "comment": "" },
      { "text": "拟好", "comment": "" }
    ],
    "is_ascii": false
  }
  ```

---

## 四、目录结构规划

```text
ms-pinyin-rime/
├── README.md                      # 项目总览与使用说明
├── RIME_INTEGRATION_PLAN.md       # 本文档（架构与实施计划）
├── ms-pinyin-rime-probe.wh.cpp    # 底层符号探测与验证 Mod（保留用于后续 Windows 更新排查）
├── mod/
│   └── ms-pinyin-rime.wh.cpp      # 正式 Windhawk Mod（单文件，便于直接复制到 Windhawk）
└── bridge/
    ├── CMakeLists.txt             # 构建 rime-bridge.exe
    ├── src/
    │   ├── main.cpp               # 进程入口、托盘菜单（重新部署/重启/退出）
    │   ├── rime_host.h/.cpp       # 动态加载 rime.dll（LoadLibraryW），封装 RimeApi
    │   ├── pipe_server.h/.cpp     # Named Pipe 服务端与协议分发
    │   └── protocol.h             # 请求/响应数据结构与 JSON 编解码
    └── third_party/
        └── rime_api.h             # 官方 librime C API 头文件（仅需单个头文件）
```

> **`rime.dll` 获取方式**：`rime_host` 通过 `LoadLibraryW` 动态加载 `rime.dll`（优先同目录，其次自动探测小狼毫 Weasel 安装目录），编译 `bridge` 时仅需 `rime_api.h` 头文件，无需引入复杂的静态库链接依赖。

---

## 五、分阶段实施里程碑

### 阶段 1：自主驱动原生 UI 补齐验证（预计 1 次小探针迭代）
在正式写 `rime-bridge` 前，先用探针补齐最后 3 个未实测的底层细节：
1. **完全脱离微软拼音弹出候选窗**：在 `CandidateClient::Initialize` 捕获 `CandidateClient*`，测试不经过微软拼音原生引擎、直接 `CreateCandidateList` + `SubmitCandidateList(pList, 0, pHandler)` 能否独立弹出原生候选窗（确认 `pHandler` 传 `nullptr` 是否可行，还是需要捕获/伪造一个最小 `ICandidateUIHandler2`）。
2. **预编辑下划线与高亮项**：确认 `_UpdateText(L"", preedit)` 与 `_UpdateText(preedit, L"")` 的视觉区别，以及候选高亮项的控制方式（`SubmitCommand` 或 `CandidateItem::SetStyle`）。
3. **鼠标点选事件字段**：在 `CandidateClient::HandleEvent` 中点击第 1/2/3 个候选词，从日志的 `dwords[0..3]` 确认事件类型与索引偏移。

### 阶段 2：独立 `rime-bridge.exe` MVP
1. 引入 `rime_api.h`，实现 `RimeHost` 动态加载 `rime.dll` 并初始化用户目录（支持配置指向 `%APPDATA%\Rime` 复用现有雾凇/万象配置）。
2. 实现 Named Pipe 服务端（`\\.\pipe\ms-pinyin-rime-bridge`）与 `key` / `select` / `clear` / `ping` 协议处理。
3. 编写一个极简命令行测试脚本，直接向 Pipe 发送 `n` `i` `h` `a` `o` `Space`，验证返回预编辑、候选词列表与上屏结果正确。

### 阶段 3：打通 `ms-pinyin-rime.wh.cpp` ↔ `rime-bridge.exe`
1. 实现 Named Pipe 客户端（带超时保护与断线自动降级回原生微软拼音）。
2. 实现完整 `VK` → X11 Keysym + 修饰键映射与 `OnKeyDown`/`OnKeyUp` 配对拦截。
3. 接入 `ProcessorContext::IsPasswordInput()` 密码框保护、`OnFocusRemoved` 清理、预编辑/上屏/原生候选窗实时同步。
4. 实测记事本、VS Code、浏览器、终端、UWP 应用中的连续打字、退格、翻页、选词、中英切换与 `Esc` 取消。

### 阶段 4：日常可用打磨
1. 接入 `CandidateClient::HandleEvent` 鼠标点击选词与翻页。
2. 支持候选词 `comment`（如辅助码/简拼提示）展示与高亮项同步。
3. 为 `rime-bridge.exe` 增加轻量系统托盘菜单（重新部署、打开用户目录、查看状态、开机自启）以及日志开关。
4. 兼容现有 `ms-pinyin-lock-cn`（或在 Mod 中内置可选的锁定中文开关，避免多 Mod 重复 Hook `InputService.dll`）。
