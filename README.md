# ms-pinyin-rime (探索与验证阶段)

通过 Windhawk 仅注入系统输入服务进程 `ctfmon.exe`（`InputService.dll`），验证将新版微软拼音（`ChxIME` / `TSF3`）的内核替换为 Rime 的可行性。

## 本阶段核心符号逆向发现

通过解析本机 `C:\Windows\System32\InputService.dll` 的公开 PDB 符号与反汇编，确认了以下关键细节：

1. **按键入口与截停机制（`InputMethodHostTSF3::OnKeyDown` / `OnKeyUp`）**
   - `ICoreTextKeyEventArgs`（继承自 `IInspectable`，虚表前 6 项为 `0..5`）：
     - `vtable[6]` (`+0x30`)：`get_Key(ICoreTextKey**)`
     - `vtable[7]` (`+0x38`)：`get_Handled(uint8_t*)`
     - `vtable[8]` (`+0x40`)：`put_Handled(uint8_t)`
   - `ICoreTextKey`（继承自 `IInspectable`）：
     - `vtable[7]` (`+0x38`)：设备/软键盘标志
     - `vtable[9]` (`+0x48`)：`get_UnicodeString(HSTRING*)`
     - `vtable[10]` (`+0x50`)：`get_KeyStatus(uint32_t*)`
     - `vtable[11]` (`+0x58`)：`get_VirtualKey(uint32_t*)`
   - `ChxIME::STRING_KEY_EVENT`（x64 布局）：
     - `+0x00..+0x1F`：MSVC `std::wstring`（SSO 缓冲区 / 指针、长度 `+0x10`、容量 `+0x18`）
     - `+0x20` (`uint16_t`)：修饰键状态
     - `+0x22` (`uint16_t`)：事件标志（`0x0001` = KeyDown，`0x0004` = KeyUp）
     - `+0x28` / `+0x5C` (`uint16_t`)：虚拟键码 `VK`
     - `+0x50` (`uint32_t`)：按键状态

2. **编辑缓冲区陷阱（`EditBufferClientTSF3`）**
   - 符号表中的 `InsertText` 与 `InsertChar` 均返回 `E_NOTIMPL`（`0x80004001`）。
   - 真正执行 TSF3 预编辑与上屏的是三步组合：`_StartComposition()` → `_UpdateText(text, composing)` → `_CompleteComposition(0)`。

3. **原生候选窗接口（`CandidateClient` / `CandidateList` / `CandidateItem`）**
   - `CandidateList` 与 `CandidateItem` 虽为双接口 WRL 对象，但 `Clear`、`AddItem`、`GetCount`、`GetItem`、`SetDisplayString`、`GetDisplayStringRef` 全部位于主接口（`this` 偏移 `0`），可直接传入 `ICandidateList*` / `ICandidateItem*` 调用。
   - `CandidateList::AddItem` 与 `CandidateList::GetItem` 内部均会调用 `AddRef()`，调用方使用完毕后需配对 `Release()`。

## 探针 Mod 使用说明

核心文件：[ms-pinyin-rime-probe.wh.cpp](file:///c:/Users/17904/Desktop/ms-pinyin-rime/ms-pinyin-rime-probe.wh.cpp)

1. 在 Windhawk 中新建 Mod，复制 [ms-pinyin-rime-probe.wh.cpp](file:///c:/Users/17904/Desktop/ms-pinyin-rime/ms-pinyin-rime-probe.wh.cpp) 全部内容并编译。
2. 在任务管理器中结束 **`CTF 加载程序`（`ctfmon.exe`）**，等待系统自动重启该进程完成注入。
3. 打开 Windhawk 的 **Log output**，确认 `[Init]` 日志中各符号均为 `1`（成功绑定）。
4. 分三步在 Windhawk Mod **Settings** 中实时切换验证（无需重启 `ctfmon.exe`）：
   - **第一步（默认）**：直接用微软拼音打字，观察 `[Key]`、`[Edit]`、`[Cand]` 日志，确认完整调用链。
   - **第二步（开启 `interceptTestKey`）**：在微软拼音下按任意键，确认按键被彻底吞掉不进入编辑器；再开启 `insertCharOnIntercept`，验证能否直接上屏 `'测'`。
   - **第三步（关闭 `interceptTestKey`，开启 `overrideCandidates`）**：随便输入拼音，Win11 原生候选框会按原生数量显示 `Rime测试1` ~ `Rime测试N`；按**空格**上屏 `Rime测试1`，按数字键 **`1`~`9`** 上屏对应的 `Rime测试i`（直接原地替换预编辑串并完成上屏）。
