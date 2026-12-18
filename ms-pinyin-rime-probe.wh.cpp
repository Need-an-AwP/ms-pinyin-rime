// ==WindhawkMod==
// @id              ms-pinyin-rime-probe
// @name            微软拼音输入拦截与候选覆盖测试探针 (MS Pinyin Rime Probe)
// @description     探测 InputService.dll (ChxIME / TSF3) 按键、预编辑与原生候选窗管线，验证按键截停、直接上屏与原生候选词覆盖能力
// @version         0.1
// @author          You
// @include         ctfmon.exe
// @license         MIT
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# 微软拼音输入拦截与候选覆盖测试探针 (ms-pinyin-rime-probe)

本 Mod 仅注入系统输入服务进程 `ctfmon.exe`（`InputService.dll`），用于验证“借壳微软拼音接入 Rime”的三个核心前提：
1. **全链路观测（默认开启，零侵入）**：记录 `InputMethodHostTSF3::OnKeyDown/OnKeyUp`、`ToStringKeyEvent`、`InputMethodPinyin::ProcessStringKey`、`VKeyHandlerPinyin::HandleStringKey`、`EditBufferClientTSF3`、`CandidateClient::SubmitCandidateList/Hide/HandleEvent` 的真实触发顺序、按键字段与候选词内容。
2. **按键截停验证（设置中可选开启）**：在 `InputMethodHostTSF3::OnKeyDown/OnKeyUp` 中针对指定测试键（默认 `F8` = `0x77`）调用 `ICoreTextKeyEventArgs::put_Handled(1)` 并直接返回 `S_OK`，验证按键是否被彻底吞掉而不泄漏给宿主应用；可选同时调用 `EditBufferClientTSF3::InsertChar` 验证直接上屏。
3. **原生候选窗覆盖验证（设置中可选开启）**：在 `CandidateClient::SubmitCandidateList` 中清空微软拼音原生候选词，注入自定义 `CandidateItem`（`Rime测试1` / `Rime测试2` / `Rime测试3`），验证 Win11 原生 Fluent 候选窗是否直接渲染自定义候选。

## 使用步骤
1. 在 Windhawk 中新建 Mod，将本文件完整粘贴并编译。
2. 首次启用或重新编译后，在任务管理器中结束 **`CTF 加载程序`（`ctfmon.exe`）**（系统会自动重启它并完成注入）。
3. 在 Windhawk 中打开 **Log output（日志输出）**，切换到微软拼音中文模式打字即可看到完整链路日志。
4. 在 Mod 的 **Settings（设置）** 中可实时开关“按键拦截测试”与“候选词覆盖测试”，无需重启 `ctfmon.exe`。
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- logKeys: true
  $name: 记录按键管线日志
  $description: 记录 OnKeyDown/OnKeyUp、ToStringKeyEvent、ProcessStringKey、VKeyHandlerPinyin::HandleStringKey
- logCandidates: true
  $name: 记录候选窗管线日志
  $description: 记录 SubmitCandidateList（含前 5 个候选文本）、Hide、HideAll、HandleEvent
- logEditBuffer: true
  $name: 记录编辑缓冲区与焦点日志
  $description: 记录 OnFocusEntered/Removed、SetEditBuffer、_StartComposition、_CompleteComposition、RefreshComposition、InsertChar
- interceptTestKey: false
  $name: 开启测试键截停验证
  $description: 在 OnKeyDown/OnKeyUp 中拦截下方指定的虚拟键码（put_Handled=1 且不调用原函数），验证是否彻底吞掉按键
- testVirtualKey: 119
  $name: 测试截停的虚拟键码 (十进制)
  $description: 默认 119 (0x77 = F8)。也可设为 90 (0x5A = Z) 或 65 (0x41 = A) 做字母键拦截测试
- insertCharOnIntercept: false
  $name: 截停测试键时尝试上屏字符
  $description: 开启后，在截停测试键时调用 EditBufferClientTSF3::InsertChar(L'测') 验证直接上屏通道
- overrideCandidates: false
  $name: 开启原生候选窗覆盖验证
  $description: 在 SubmitCandidateList 中清空原生候选词并替换为自定义测试候选（Rime测试1/2/3）
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cwchar>
#include <string>

namespace {

#ifdef _WIN64
#define WH_THISCALL __cdecl
#define THIS_DECL void* pThis
#define THIS_DECL_COMMA void* pThis,
#define THIS_PASS pThis
#define THIS_PASS_COMMA pThis,
#else
#define WH_THISCALL __fastcall
#define THIS_DECL void* pThis, void*
#define THIS_DECL_COMMA void* pThis, void*,
#define THIS_PASS pThis, nullptr
#define THIS_PASS_COMMA pThis, nullptr,
#endif

// -----------------------------------------------------------------------------
// Runtime Settings (hot-reloadable via Wh_ModSettingsChanged)
// -----------------------------------------------------------------------------

struct ModSettings {
    std::atomic<bool> logKeys{true};
    std::atomic<bool> logCandidates{true};
    std::atomic<bool> logEditBuffer{true};
    std::atomic<bool> interceptTestKey{false};
    std::atomic<int> testVirtualKey{VK_F8};
    std::atomic<bool> insertCharOnIntercept{false};
    std::atomic<bool> overrideCandidates{false};
};

ModSettings g_settings;

void LoadSettings() {
    g_settings.logKeys.store(Wh_GetIntSetting(L"logKeys") != 0, std::memory_order_relaxed);
    g_settings.logCandidates.store(Wh_GetIntSetting(L"logCandidates") != 0, std::memory_order_relaxed);
    g_settings.logEditBuffer.store(Wh_GetIntSetting(L"logEditBuffer") != 0, std::memory_order_relaxed);
    g_settings.interceptTestKey.store(Wh_GetIntSetting(L"interceptTestKey") != 0, std::memory_order_relaxed);
    g_settings.testVirtualKey.store(Wh_GetIntSetting(L"testVirtualKey"), std::memory_order_relaxed);
    g_settings.insertCharOnIntercept.store(Wh_GetIntSetting(L"insertCharOnIntercept") != 0, std::memory_order_relaxed);
    g_settings.overrideCandidates.store(Wh_GetIntSetting(L"overrideCandidates") != 0, std::memory_order_relaxed);

    Wh_Log(L"[Settings] logKeys=%d logCand=%d logEdit=%d intercept=%d testVK=0x%X insertChar=%d overrideCand=%d",
           g_settings.logKeys.load() ? 1 : 0,
           g_settings.logCandidates.load() ? 1 : 0,
           g_settings.logEditBuffer.load() ? 1 : 0,
           g_settings.interceptTestKey.load() ? 1 : 0,
           g_settings.testVirtualKey.load(),
           g_settings.insertCharOnIntercept.load() ? 1 : 0,
           g_settings.overrideCandidates.load() ? 1 : 0);
}

// -----------------------------------------------------------------------------
// Minimal COM / WinRT Helpers (no extra link dependencies)
// -----------------------------------------------------------------------------

SRWLOCK g_initLock = SRWLOCK_INIT;
std::atomic<bool> g_inputServiceHooked{false};
std::atomic<void*> g_activeEditBufferClient{nullptr};

using WindowsGetStringRawBuffer_t = PCWSTR(WINAPI*)(void* hstring, UINT32* length);
using WindowsDeleteString_t = HRESULT(WINAPI*)(void* hstring);
WindowsGetStringRawBuffer_t pWindowsGetStringRawBuffer = nullptr;
WindowsDeleteString_t pWindowsDeleteString = nullptr;

void EnsureWinRtStringApis() {
    if (pWindowsGetStringRawBuffer && pWindowsDeleteString) {
        return;
    }
    HMODULE hCombase = GetModuleHandleW(L"combase.dll");
    if (!hCombase) {
        hCombase = LoadLibraryW(L"combase.dll");
    }
    if (hCombase) {
        pWindowsGetStringRawBuffer = reinterpret_cast<WindowsGetStringRawBuffer_t>(
            GetProcAddress(hCombase, "WindowsGetStringRawBuffer"));
        pWindowsDeleteString = reinterpret_cast<WindowsDeleteString_t>(
            GetProcAddress(hCombase, "WindowsDeleteString"));
    }
}

inline ULONG ComRelease(void* pObj) {
    if (!pObj) {
        return 0;
    }
    void** vtbl = *reinterpret_cast<void***>(pObj);
    if (!vtbl || !vtbl[2]) {
        return 0;
    }
    using Release_t = ULONG(WINAPI*)(void*);
    return reinterpret_cast<Release_t>(vtbl[2])(pObj);
}

// Verified from InputService.dll!ChxIME::InputMethodHostTSF3::ToStringKeyEvent & OnKeyDown:
// ICoreTextKeyEventArgs (inherits IInspectable, 6 slots [0..5]):
//   slot 6 (+0x30): HRESULT get_Key(ICoreTextKey** value)
//   slot 7 (+0x38): HRESULT get_Handled(unsigned char* value)
//   slot 8 (+0x40): HRESULT put_Handled(unsigned char value)
//
// ICoreTextKey (inherits IInspectable, 6 slots [0..5]):
//   slot 7  (+0x38): HRESULT get_DeviceType/IsSoftware(uint32_t* value)
//   slot 9  (+0x48): HRESULT get_UnicodeString(HSTRING* value)
//   slot 10 (+0x50): HRESULT get_KeyStatus(uint32_t* value)
//   slot 11 (+0x58): HRESULT get_VirtualKey(uint32_t* value)

struct CoreKeyInfo {
    bool valid = false;
    uint32_t virtualKey = 0;
    uint32_t keyStatus = 0;
    uint32_t deviceFlag = 0;
    unsigned char handled = 0;
    std::wstring unicode;
};

CoreKeyInfo ReadCoreTextKeyEventArgs(void* pKeyEventArgs) {
    CoreKeyInfo info;
    if (!pKeyEventArgs) {
        return info;
    }
    void** argsVtbl = *reinterpret_cast<void***>(pKeyEventArgs);
    if (!argsVtbl) {
        return info;
    }

    using GetKey_t = HRESULT(WINAPI*)(void*, void**);
    using GetHandled_t = HRESULT(WINAPI*)(void*, unsigned char*);

    if (argsVtbl[7]) {
        reinterpret_cast<GetHandled_t>(argsVtbl[7])(pKeyEventArgs, &info.handled);
    }

    void* pKey = nullptr;
    if (!argsVtbl[6] || FAILED(reinterpret_cast<GetKey_t>(argsVtbl[6])(pKeyEventArgs, &pKey)) || !pKey) {
        return info;
    }

    void** keyVtbl = *reinterpret_cast<void***>(pKey);
    if (keyVtbl) {
        using GetU32_t = HRESULT(WINAPI*)(void*, uint32_t*);
        using GetHstr_t = HRESULT(WINAPI*)(void*, void**);

        if (keyVtbl[11] && SUCCEEDED(reinterpret_cast<GetU32_t>(keyVtbl[11])(pKey, &info.virtualKey))) {
            info.valid = true;
        }
        if (keyVtbl[10]) {
            reinterpret_cast<GetU32_t>(keyVtbl[10])(pKey, &info.keyStatus);
        }
        if (keyVtbl[7]) {
            reinterpret_cast<GetU32_t>(keyVtbl[7])(pKey, &info.deviceFlag);
        }
        if (keyVtbl[9]) {
            EnsureWinRtStringApis();
            void* hstr = nullptr;
            if (SUCCEEDED(reinterpret_cast<GetHstr_t>(keyVtbl[9])(pKey, &hstr)) && hstr) {
                if (pWindowsGetStringRawBuffer) {
                    UINT32 len = 0;
                    PCWSTR raw = pWindowsGetStringRawBuffer(hstr, &len);
                    if (raw && len > 0) {
                        info.unicode.assign(raw, len);
                    }
                }
                if (pWindowsDeleteString) {
                    pWindowsDeleteString(hstr);
                }
            }
        }
    }

    ComRelease(pKey);
    return info;
}

bool SetCoreTextKeyEventHandled(void* pKeyEventArgs, bool handled) {
    if (!pKeyEventArgs) {
        return false;
    }
    void** argsVtbl = *reinterpret_cast<void***>(pKeyEventArgs);
    if (!argsVtbl || !argsVtbl[8]) {
        return false;
    }
    using PutHandled_t = HRESULT(WINAPI*)(void*, unsigned char);
    HRESULT hr = reinterpret_cast<PutHandled_t>(argsVtbl[8])(pKeyEventArgs, handled ? 1 : 0);
    return SUCCEEDED(hr);
}

// Verified from InputService.dll!ChxIME::InputMethodHostTSF3::ToStringKeyEvent (x64):
//   +0x00..+0x1F : MSVC std::wstring (buf/ptr at +0x00, size at +0x10, cap at +0x18)
//   +0x20 (u16)  : modifier state
//   +0x22 (u16)  : event flags (0x0001 = KeyDown, 0x0004 = KeyUp, 0x4000 vs 0x0010 = sw/hw)
//   +0x28 (u16)  : virtual key
//   +0x50 (u32)  : key status
//   +0x5C (u16)  : virtual key (copy)
struct StringKeyEventSummary {
    std::wstring text;
    uint16_t modState = 0;
    uint16_t flags = 0;
    uint16_t vk1 = 0;
    uint32_t status = 0;
    uint16_t vk2 = 0;
};

StringKeyEventSummary ReadStringKeyEvent(const void* pEvt) {
    StringKeyEventSummary s;
    if (!pEvt) {
        return s;
    }
#ifdef _WIN64
    const auto* bytes = reinterpret_cast<const uint8_t*>(pEvt);
    uint64_t len = *reinterpret_cast<const uint64_t*>(bytes + 0x10);
    uint64_t cap = *reinterpret_cast<const uint64_t*>(bytes + 0x18);
    if (len > 0 && len < 64) {
        const wchar_t* ptr = (cap >= 8)
            ? *reinterpret_cast<const wchar_t* const*>(bytes + 0x00)
            : reinterpret_cast<const wchar_t*>(bytes + 0x00);
        if (ptr) {
            s.text.assign(ptr, static_cast<size_t>(len));
        }
    }
    s.modState = *reinterpret_cast<const uint16_t*>(bytes + 0x20);
    s.flags = *reinterpret_cast<const uint16_t*>(bytes + 0x22);
    s.vk1 = *reinterpret_cast<const uint16_t*>(bytes + 0x28);
    s.status = *reinterpret_cast<const uint32_t*>(bytes + 0x50);
    s.vk2 = *reinterpret_cast<const uint16_t*>(bytes + 0x5C);
#endif
    return s;
}

const wchar_t* GetFileNamePart(const wchar_t* path) {
    if (!path) {
        return L"";
    }
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* fslash = wcsrchr(path, L'/');
    const wchar_t* sep = (slash > fslash) ? slash : fslash;
    return sep ? (sep + 1) : path;
}

// -----------------------------------------------------------------------------
// Function Pointers for CandidateList / CandidateItem / EditBufferClientTSF3
// -----------------------------------------------------------------------------

using CandItem_Create_t = HRESULT(__cdecl*)(void** ppItem);
CandItem_Create_t CandItem_Create = nullptr;

using CandItem_SetDisplayString_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA const wchar_t* pszText);
CandItem_SetDisplayString_t CandItem_SetDisplayString = nullptr;

using CandItem_GetDisplayStringRef_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA const wchar_t** ppszText);
CandItem_GetDisplayStringRef_t CandItem_GetDisplayStringRef = nullptr;

using CandList_AddItem_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pItem);
CandList_AddItem_t CandList_AddItem = nullptr;

using CandList_Clear_t = HRESULT(WH_THISCALL*)(THIS_DECL);
CandList_Clear_t CandList_Clear = nullptr;

using CandList_GetCount_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int* pCount);
CandList_GetCount_t CandList_GetCount = nullptr;

using CandList_GetItem_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int index, void** ppItem);
CandList_GetItem_t CandList_GetItem = nullptr;

using EditBuf_InsertChar_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned short ch);
EditBuf_InsertChar_t EditBuf_InsertChar_Original = nullptr;

// -----------------------------------------------------------------------------
// 1. Key Pipeline Hooks
// -----------------------------------------------------------------------------

using Host_OnKeyDown_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs);
Host_OnKeyDown_t Host_OnKeyDown_Original = nullptr;

HRESULT WH_THISCALL Host_OnKeyDown_Hook(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs) {
    CoreKeyInfo before = ReadCoreTextKeyEventArgs(pKeyEventArgs);

    if (g_settings.interceptTestKey.load(std::memory_order_relaxed) &&
        before.valid &&
        static_cast<int>(before.virtualKey) == g_settings.testVirtualKey.load(std::memory_order_relaxed)) {
        bool putOk = SetCoreTextKeyEventHandled(pKeyEventArgs, true);
        Wh_Log(L"[INTERCEPT][OnKeyDown] SWALLOWED VK=0x%02X text='%s' put_Handled(1)=%d",
               before.virtualKey,
               before.unicode.c_str(),
               putOk ? 1 : 0);

        if (g_settings.insertCharOnIntercept.load(std::memory_order_relaxed)) {
            void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);
            if (pEditBuf && EditBuf_InsertChar_Original) {
                HRESULT hrIns = EditBuf_InsertChar_Original(
#ifdef _WIN64
                    pEditBuf,
#else
                    pEditBuf, nullptr,
#endif
                    L'测');
                Wh_Log(L"[INTERCEPT][InsertChar] pEditBuf=%p InsertChar(L'测') hr=0x%08lX",
                       pEditBuf,
                       static_cast<unsigned long>(hrIns));
            } else {
                Wh_Log(L"[INTERCEPT][InsertChar] skipped (pEditBuf=%p, fn=%d)",
                       pEditBuf,
                       EditBuf_InsertChar_Original != nullptr);
            }
        }
        return S_OK;
    }

    HRESULT hr = Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);

    if (g_settings.logKeys.load(std::memory_order_relaxed)) {
        CoreKeyInfo after = ReadCoreTextKeyEventArgs(pKeyEventArgs);
        Wh_Log(L"[Key][OnKeyDown] host=%p VK=0x%02X text='%s' status=0x%X dev=%u handled:%u->%u hr=0x%08lX",
               pThis,
               before.virtualKey,
               before.unicode.c_str(),
               before.keyStatus,
               before.deviceFlag,
               before.handled,
               after.handled,
               static_cast<unsigned long>(hr));
    }
    return hr;
}

using Host_OnKeyUp_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs);
Host_OnKeyUp_t Host_OnKeyUp_Original = nullptr;

HRESULT WH_THISCALL Host_OnKeyUp_Hook(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs) {
    CoreKeyInfo before = ReadCoreTextKeyEventArgs(pKeyEventArgs);

    if (g_settings.interceptTestKey.load(std::memory_order_relaxed) &&
        before.valid &&
        static_cast<int>(before.virtualKey) == g_settings.testVirtualKey.load(std::memory_order_relaxed)) {
        bool putOk = SetCoreTextKeyEventHandled(pKeyEventArgs, true);
        Wh_Log(L"[INTERCEPT][OnKeyUp] SWALLOWED VK=0x%02X put_Handled(1)=%d",
               before.virtualKey,
               putOk ? 1 : 0);
        return S_OK;
    }

    HRESULT hr = Host_OnKeyUp_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);

    if (g_settings.logKeys.load(std::memory_order_relaxed)) {
        CoreKeyInfo after = ReadCoreTextKeyEventArgs(pKeyEventArgs);
        Wh_Log(L"[Key][OnKeyUp]   host=%p VK=0x%02X handled:%u->%u hr=0x%08lX",
               pThis,
               before.virtualKey,
               before.handled,
               after.handled,
               static_cast<unsigned long>(hr));
    }
    return hr;
}

using Host_ToStringKeyEvent_t = HRESULT(__cdecl*)(void* pContext, void* pKeyEventArgs, bool isKeyDown, void* pOutEvt);
Host_ToStringKeyEvent_t Host_ToStringKeyEvent_Original = nullptr;

HRESULT __cdecl Host_ToStringKeyEvent_Hook(void* pContext, void* pKeyEventArgs, bool isKeyDown, void* pOutEvt) {
    HRESULT hr = Host_ToStringKeyEvent_Original(pContext, pKeyEventArgs, isKeyDown, pOutEvt);
    if (SUCCEEDED(hr) && g_settings.logKeys.load(std::memory_order_relaxed)) {
        StringKeyEventSummary s = ReadStringKeyEvent(pOutEvt);
        Wh_Log(L"[Key][ToStrEvt]  down=%d text='%s' mod=0x%04X flags=0x%04X vk1=0x%02X vk2=0x%02X status=0x%X",
               isKeyDown ? 1 : 0,
               s.text.c_str(),
               s.modState,
               s.flags,
               s.vk1,
               s.vk2,
               s.status);
    }
    return hr;
}

using ImPinyin_ProcessStringKey_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA const void* pStrKeyEvt);
ImPinyin_ProcessStringKey_t ImPinyin_ProcessStringKey_Original = nullptr;

HRESULT WH_THISCALL ImPinyin_ProcessStringKey_Hook(THIS_DECL_COMMA const void* pStrKeyEvt) {
    HRESULT hr = ImPinyin_ProcessStringKey_Original(THIS_PASS_COMMA pStrKeyEvt);
    if (g_settings.logKeys.load(std::memory_order_relaxed)) {
        StringKeyEventSummary s = ReadStringKeyEvent(pStrKeyEvt);
        Wh_Log(L"[Key][ProcStrKey] pinyin=%p text='%s' flags=0x%04X vk=0x%02X hr=0x%08lX",
               pThis,
               s.text.c_str(),
               s.flags,
               s.vk1,
               static_cast<unsigned long>(hr));
    }
    return hr;
}

using VKeyPinyin_HandleStringKey_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA const void* pStrKeyEvt, bool* pOut1, bool* pOut2);
VKeyPinyin_HandleStringKey_t VKeyPinyin_HandleStringKey_Original = nullptr;

HRESULT WH_THISCALL VKeyPinyin_HandleStringKey_Hook(THIS_DECL_COMMA const void* pStrKeyEvt, bool* pOut1, bool* pOut2) {
    HRESULT hr = VKeyPinyin_HandleStringKey_Original(THIS_PASS_COMMA pStrKeyEvt, pOut1, pOut2);
    if (g_settings.logKeys.load(std::memory_order_relaxed)) {
        StringKeyEventSummary s = ReadStringKeyEvent(pStrKeyEvt);
        Wh_Log(L"[Key][VKeyPinyin] vk=0x%02X text='%s' out1=%d out2=%d hr=0x%08lX",
               s.vk1,
               s.text.c_str(),
               pOut1 ? (*pOut1 ? 1 : 0) : -1,
               pOut2 ? (*pOut2 ? 1 : 0) : -1,
               static_cast<unsigned long>(hr));
    }
    return hr;
}

// -----------------------------------------------------------------------------
// 2. Focus & EditBuffer Pipeline Hooks
// -----------------------------------------------------------------------------

using Host_OnFocusEntered_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pArgs);
Host_OnFocusEntered_t Host_OnFocusEntered_Original = nullptr;

HRESULT WH_THISCALL Host_OnFocusEntered_Hook(THIS_DECL_COMMA void* pContext, void* pArgs) {
    HRESULT hr = Host_OnFocusEntered_Original(THIS_PASS_COMMA pContext, pArgs);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Focus] OnFocusEntered host=%p ctx=%p hr=0x%08lX",
               pThis, pContext, static_cast<unsigned long>(hr));
    }
    return hr;
}

using Host_OnFocusRemoved_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pArgs);
Host_OnFocusRemoved_t Host_OnFocusRemoved_Original = nullptr;

HRESULT WH_THISCALL Host_OnFocusRemoved_Hook(THIS_DECL_COMMA void* pContext, void* pArgs) {
    g_activeEditBufferClient.store(nullptr, std::memory_order_release);
    HRESULT hr = Host_OnFocusRemoved_Original(THIS_PASS_COMMA pContext, pArgs);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Focus] OnFocusRemoved host=%p ctx=%p hr=0x%08lX",
               pThis, pContext, static_cast<unsigned long>(hr));
    }
    return hr;
}

using EditBuf_SetEditBuffer_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pEditBuf);
EditBuf_SetEditBuffer_t EditBuf_SetEditBuffer_Original = nullptr;

HRESULT WH_THISCALL EditBuf_SetEditBuffer_Hook(THIS_DECL_COMMA void* pEditBuf) {
    g_activeEditBufferClient.store(pEditBuf ? pThis : nullptr, std::memory_order_release);
    HRESULT hr = EditBuf_SetEditBuffer_Original(THIS_PASS_COMMA pEditBuf);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Edit] SetEditBuffer client=%p editBuf=%p hr=0x%08lX",
               pThis, pEditBuf, static_cast<unsigned long>(hr));
    }
    return hr;
}

using EditBuf_StartComposition_t = HRESULT(WH_THISCALL*)(THIS_DECL);
EditBuf_StartComposition_t EditBuf_StartComposition_Original = nullptr;

HRESULT WH_THISCALL EditBuf_StartComposition_Hook(THIS_DECL) {
    HRESULT hr = EditBuf_StartComposition_Original(THIS_PASS);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Edit] _StartComposition client=%p hr=0x%08lX",
               pThis, static_cast<unsigned long>(hr));
    }
    return hr;
}

using EditBuf_CompleteComposition_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA int options);
EditBuf_CompleteComposition_t EditBuf_CompleteComposition_Original = nullptr;

HRESULT WH_THISCALL EditBuf_CompleteComposition_Hook(THIS_DECL_COMMA int options) {
    HRESULT hr = EditBuf_CompleteComposition_Original(THIS_PASS_COMMA options);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Edit] _CompleteComposition client=%p options=%d hr=0x%08lX",
               pThis, options, static_cast<unsigned long>(hr));
    }
    return hr;
}

using EditBuf_RefreshComposition_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pPool);
EditBuf_RefreshComposition_t EditBuf_RefreshComposition_Original = nullptr;

HRESULT WH_THISCALL EditBuf_RefreshComposition_Hook(THIS_DECL_COMMA void* pPool) {
    g_activeEditBufferClient.store(pThis, std::memory_order_release);
    HRESULT hr = EditBuf_RefreshComposition_Original(THIS_PASS_COMMA pPool);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Edit] RefreshComposition client=%p pool=%p hr=0x%08lX",
               pThis, pPool, static_cast<unsigned long>(hr));
    }
    return hr;
}

HRESULT WH_THISCALL EditBuf_InsertChar_Hook(THIS_DECL_COMMA unsigned short ch) {
    HRESULT hr = EditBuf_InsertChar_Original(THIS_PASS_COMMA ch);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Edit] InsertChar client=%p ch=0x%04X ('%lc') hr=0x%08lX",
               pThis, ch, static_cast<wchar_t>(ch), static_cast<unsigned long>(hr));
    }
    return hr;
}

// -----------------------------------------------------------------------------
// 3. Candidate Window Pipeline Hooks
// -----------------------------------------------------------------------------

std::wstring FormatCandidatePreview(void* pCandList, unsigned int* outCount) {
    if (outCount) {
        *outCount = 0;
    }
    if (!pCandList || !CandList_GetCount || !CandList_GetItem || !CandItem_GetDisplayStringRef) {
        return L"<unavailable>";
    }

    unsigned int count = 0;
    if (FAILED(CandList_GetCount(
#ifdef _WIN64
            pCandList,
#else
            pCandList, nullptr,
#endif
            &count))) {
        return L"<GetCount failed>";
    }
    if (outCount) {
        *outCount = count;
    }

    std::wstring preview;
    unsigned int show = (count < 5) ? count : 5;
    for (unsigned int i = 0; i < show; ++i) {
        void* pItem = nullptr;
        if (SUCCEEDED(CandList_GetItem(
#ifdef _WIN64
                pCandList,
#else
                pCandList, nullptr,
#endif
                i, &pItem)) && pItem) {
            const wchar_t* pszText = nullptr;
            if (SUCCEEDED(CandItem_GetDisplayStringRef(
#ifdef _WIN64
                    pItem,
#else
                    pItem, nullptr,
#endif
                    &pszText)) && pszText) {
                if (!preview.empty()) {
                    preview += L" | ";
                }
                preview += pszText;
            }
            ComRelease(pItem);
        }
    }
    return preview;
}

using CandClient_SubmitCandidateList_t =
    HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pCandList, unsigned int listType, void* pHandler);
CandClient_SubmitCandidateList_t CandClient_SubmitCandidateList_Original = nullptr;

HRESULT WH_THISCALL CandClient_SubmitCandidateList_Hook(
    THIS_DECL_COMMA void* pCandList,
    unsigned int listType,
    void* pHandler) {
    if (g_settings.logCandidates.load(std::memory_order_relaxed)) {
        unsigned int count = 0;
        std::wstring preview = FormatCandidatePreview(pCandList, &count);
        Wh_Log(L"[Cand][Submit] client=%p list=%p type=%u handler=%p count=%u items=[%s]",
               pThis, pCandList, listType, pHandler, count, preview.c_str());
    }

    if (g_settings.overrideCandidates.load(std::memory_order_relaxed) &&
        pCandList &&
        CandList_Clear &&
        CandItem_Create &&
        CandItem_SetDisplayString &&
        CandList_AddItem) {
        HRESULT hrClear = CandList_Clear(
#ifdef _WIN64
            pCandList
#else
            pCandList, nullptr
#endif
        );
        if (SUCCEEDED(hrClear)) {
            static constexpr const wchar_t* kTestCandidates[] = {
                L"Rime测试1",
                L"Rime测试2",
                L"Rime测试3",
            };
            int added = 0;
            for (const wchar_t* text : kTestCandidates) {
                void* pNewItem = nullptr;
                if (SUCCEEDED(CandItem_Create(&pNewItem)) && pNewItem) {
                    if (SUCCEEDED(CandItem_SetDisplayString(
#ifdef _WIN64
                            pNewItem,
#else
                            pNewItem, nullptr,
#endif
                            text)) &&
                        SUCCEEDED(CandList_AddItem(
#ifdef _WIN64
                            pCandList,
#else
                            pCandList, nullptr,
#endif
                            pNewItem))) {
                        ++added;
                    }
                    ComRelease(pNewItem);
                }
            }
            Wh_Log(L"[OVERRIDE][Submit] Replaced native candidates with %d custom items", added);
        } else {
            Wh_Log(L"[OVERRIDE][Submit] CandidateList::Clear failed hr=0x%08lX",
                   static_cast<unsigned long>(hrClear));
        }
    }

    return CandClient_SubmitCandidateList_Original(THIS_PASS_COMMA pCandList, listType, pHandler);
}

using CandClient_Hide_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int listType);
CandClient_Hide_t CandClient_Hide_Original = nullptr;

HRESULT WH_THISCALL CandClient_Hide_Hook(THIS_DECL_COMMA unsigned int listType) {
    HRESULT hr = CandClient_Hide_Original(THIS_PASS_COMMA listType);
    if (g_settings.logCandidates.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Cand][Hide] client=%p type=%u hr=0x%08lX",
               pThis, listType, static_cast<unsigned long>(hr));
    }
    return hr;
}

using CandClient_HandleEvent_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA const void* pEvent);
CandClient_HandleEvent_t CandClient_HandleEvent_Original = nullptr;

HRESULT WH_THISCALL CandClient_HandleEvent_Hook(THIS_DECL_COMMA const void* pEvent) {
    if (g_settings.logCandidates.load(std::memory_order_relaxed) && pEvent) {
        const auto* dwords = reinterpret_cast<const uint32_t*>(pEvent);
        Wh_Log(L"[Cand][HandleEvent] client=%p evt=%p dwords=[0x%X, 0x%X, 0x%X, 0x%X]",
               pThis, pEvent, dwords[0], dwords[1], dwords[2], dwords[3]);
    }
    return CandClient_HandleEvent_Original(THIS_PASS_COMMA pEvent);
}

// -----------------------------------------------------------------------------
// Symbol Binding & Deferred Loading
// -----------------------------------------------------------------------------

bool SetupInputServiceHooks(HMODULE hInputService) {
    if (!hInputService || g_inputServiceHooked.load(std::memory_order_acquire)) {
        return false;
    }

    AcquireSRWLockExclusive(&g_initLock);
    if (g_inputServiceHooked.load(std::memory_order_relaxed)) {
        ReleaseSRWLockExclusive(&g_initLock);
        return false;
    }

    WindhawkUtils::SYMBOL_HOOK hooks[] = {
        // --- Key Pipeline ---
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnKeyDown(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct Windows::UI::Text::Core::ICoreTextKeyEventArgs *))",
            },
            &Host_OnKeyDown_Original,
            Host_OnKeyDown_Hook,
            true,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnKeyUp(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct Windows::UI::Text::Core::ICoreTextKeyEventArgs *))",
            },
            &Host_OnKeyUp_Original,
            Host_OnKeyUp_Hook,
            true,
        },
        {
            {
                LR"(private: static long __cdecl ChxIME::InputMethodHostTSF3::ToStringKeyEvent(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct Windows::UI::Text::Core::ICoreTextKeyEventArgs *,bool,struct ChxIME::STRING_KEY_EVENT *))",
            },
            &Host_ToStringKeyEvent_Original,
            Host_ToStringKeyEvent_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::InputMethodPinyin::ProcessStringKey(struct ChxIME::STRING_KEY_EVENT const &))",
            },
            &ImPinyin_ProcessStringKey_Original,
            ImPinyin_ProcessStringKey_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::VKeyHandlerPinyin::HandleStringKey(struct ChxIME::STRING_KEY_EVENT const *,bool *,bool *))",
            },
            &VKeyPinyin_HandleStringKey_Original,
            VKeyPinyin_HandleStringKey_Hook,
            true,
        },

        // --- Focus & EditBuffer Pipeline ---
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnFocusEntered(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct IInspectable *))",
            },
            &Host_OnFocusEntered_Original,
            Host_OnFocusEntered_Hook,
            true,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnFocusRemoved(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct IInspectable *))",
            },
            &Host_OnFocusRemoved_Original,
            Host_OnFocusRemoved_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::EditBufferClientTSF3::SetEditBuffer(struct IUnknown *))",
            },
            &EditBuf_SetEditBuffer_Original,
            EditBuf_SetEditBuffer_Hook,
            true,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::EditBufferClientTSF3::_StartComposition(void))",
            },
            &EditBuf_StartComposition_Original,
            EditBuf_StartComposition_Hook,
            true,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::EditBufferClientTSF3::_CompleteComposition(enum Windows::UI::Text::Core::CoreTextCompositionCompleteOptions))",
            },
            &EditBuf_CompleteComposition_Original,
            EditBuf_CompleteComposition_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::EditBufferClientTSF3::RefreshComposition(struct IUnknown *))",
            },
            &EditBuf_RefreshComposition_Original,
            EditBuf_RefreshComposition_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::EditBufferClientTSF3::InsertChar(unsigned short))",
            },
            &EditBuf_InsertChar_Original,
            EditBuf_InsertChar_Hook,
            true,
        },

        // --- Candidate Pipeline (Hooks + Helpers) ---
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::SubmitCandidateList(struct ICandidateList *,unsigned int,struct ICandidateUIHandler2 *))",
            },
            &CandClient_SubmitCandidateList_Original,
            CandClient_SubmitCandidateList_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::Hide(unsigned int))",
            },
            &CandClient_Hide_Original,
            CandClient_Hide_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::HandleEvent(struct tagCandidateEvent const *))",
            },
            &CandClient_HandleEvent_Original,
            CandClient_HandleEvent_Hook,
            true,
        },
        {
            {
                LR"(public: static long __cdecl ChxIME::CandidateItem::CreateCandidateItem(struct ICandidateItem * *))",
                LR"(public: static long __cdecl ChxIME::CandidateItem::CreateCandidateItem(struct ICandidateItem **))",
            },
            &CandItem_Create,
            static_cast<CandItem_Create_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateItem::SetDisplayString(unsigned short const *))",
            },
            &CandItem_SetDisplayString,
            static_cast<CandItem_SetDisplayString_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateItem::GetDisplayStringRef(unsigned short const * *))",
                LR"(public: virtual long __cdecl ChxIME::CandidateItem::GetDisplayStringRef(unsigned short const **))",
            },
            &CandItem_GetDisplayStringRef,
            static_cast<CandItem_GetDisplayStringRef_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateList::AddItem(struct ICandidateItem *))",
            },
            &CandList_AddItem,
            static_cast<CandList_AddItem_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateList::Clear(void))",
            },
            &CandList_Clear,
            static_cast<CandList_Clear_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateList::GetCount(unsigned int *))",
            },
            &CandList_GetCount,
            static_cast<CandList_GetCount_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateList::GetItem(unsigned int,struct ICandidateItem * *))",
                LR"(public: virtual long __cdecl ChxIME::CandidateList::GetItem(unsigned int,struct ICandidateItem **))",
            },
            &CandList_GetItem,
            static_cast<CandList_GetItem_t>(nullptr),
            true,
        },
    };

    bool ok = WindhawkUtils::HookSymbols(hInputService, hooks, ARRAYSIZE(hooks));
    if (ok) {
        g_inputServiceHooked.store(true, std::memory_order_release);
    }

    Wh_Log(L"[Init] HookSymbols ok=%d", ok ? 1 : 0);
    Wh_Log(L"[Init] Keys: OnKeyDown=%d OnKeyUp=%d ToStrEvt=%d ProcStrKey=%d VKeyPinyin=%d",
           Host_OnKeyDown_Original != nullptr,
           Host_OnKeyUp_Original != nullptr,
           Host_ToStringKeyEvent_Original != nullptr,
           ImPinyin_ProcessStringKey_Original != nullptr,
           VKeyPinyin_HandleStringKey_Original != nullptr);
    Wh_Log(L"[Init] Edit: FocusIn=%d FocusOut=%d SetBuf=%d StartComp=%d CompleteComp=%d RefreshComp=%d InsertChar=%d",
           Host_OnFocusEntered_Original != nullptr,
           Host_OnFocusRemoved_Original != nullptr,
           EditBuf_SetEditBuffer_Original != nullptr,
           EditBuf_StartComposition_Original != nullptr,
           EditBuf_CompleteComposition_Original != nullptr,
           EditBuf_RefreshComposition_Original != nullptr,
           EditBuf_InsertChar_Original != nullptr);
    Wh_Log(L"[Init] Cand: Submit=%d Hide=%d HandleEvt=%d | Helpers: CreateItem=%d SetDisp=%d GetDisp=%d Add=%d Clear=%d GetCnt=%d GetItem=%d",
           CandClient_SubmitCandidateList_Original != nullptr,
           CandClient_Hide_Original != nullptr,
           CandClient_HandleEvent_Original != nullptr,
           CandItem_Create != nullptr,
           CandItem_SetDisplayString != nullptr,
           CandItem_GetDisplayStringRef != nullptr,
           CandList_AddItem != nullptr,
           CandList_Clear != nullptr,
           CandList_GetCount != nullptr,
           CandList_GetItem != nullptr);

    ReleaseSRWLockExclusive(&g_initLock);
    return ok;
}

using LoadLibraryExW_t = decltype(&LoadLibraryExW);
LoadLibraryExW_t LoadLibraryExW_Original = nullptr;

HMODULE WINAPI LoadLibraryExW_Hook(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    HMODULE result = LoadLibraryExW_Original(lpLibFileName, hFile, dwFlags);
    if (!result || !lpLibFileName || g_inputServiceHooked.load(std::memory_order_acquire)) {
        return result;
    }

    constexpr DWORD kDataFileFlags =
        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE;
    if (dwFlags & kDataFileFlags) {
        return result;
    }

    if (_wcsicmp(GetFileNamePart(lpLibFileName), L"InputService.dll") == 0) {
        Wh_Log(L"[Loader] InputService.dll loaded dynamically, applying hooks");
        if (SetupInputServiceHooks(result)) {
            Wh_ApplyHookOperations();
        }
    }

    return result;
}

}  // namespace

BOOL Wh_ModInit() {
    Wh_Log(L"Init ms-pinyin-rime-probe in ctfmon.exe (PID=%lu)", GetCurrentProcessId());
    LoadSettings();
    EnsureWinRtStringApis();

    if (HMODULE hInputService = GetModuleHandleW(L"InputService.dll")) {
        SetupInputServiceHooks(hInputService);
    } else {
        HMODULE hKernelBase = GetModuleHandleW(L"kernelbase.dll");
        if (!hKernelBase) {
            hKernelBase = GetModuleHandleW(L"kernel32.dll");
        }
        if (FARPROC pLoadLibraryExW =
                hKernelBase ? GetProcAddress(hKernelBase, "LoadLibraryExW") : nullptr) {
            Wh_SetFunctionHook(
                reinterpret_cast<void*>(pLoadLibraryExW),
                reinterpret_cast<void*>(LoadLibraryExW_Hook),
                reinterpret_cast<void**>(&LoadLibraryExW_Original));
            Wh_Log(L"[Loader] Waiting for InputService.dll via LoadLibraryExW");
        }
    }

    return TRUE;
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}

void Wh_ModUninit() {
    Wh_Log(L"Uninit ms-pinyin-rime-probe in ctfmon.exe (PID=%lu)", GetCurrentProcessId());
}
