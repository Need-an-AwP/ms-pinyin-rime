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
2. **按键截停验证（设置中可选开启）**：开启 `interceptTestKey` 后，在 `InputMethodHostTSF3::OnKeyDown/OnKeyUp` 中直接对所有按键调用 `ICoreTextKeyEventArgs::put_Handled(1)` 并返回 `S_OK`（不调用原函数），验证按键是否被彻底吞掉而不泄漏给宿主应用；可选同时调用 `EditBufferClientTSF3::InsertChar` 验证直接上屏。
3. **原生候选窗覆盖 + 选词上屏验证（设置中可选开启）**：在 `CandidateClient::SubmitCandidateList` 中按原生候选数量 `N` 将全部候选替换为 `Rime测试1` ~ `Rime测试N`；按下空格或数字键 `1`~`9` 时截停选词按键，直接通过 `_UpdateText` + `_CompleteComposition` 将对应的 `Rime测试i` 上屏。
4. **完全绕过原生引擎验证（设置中可选开启 `standaloneBypass`）**：完全不调用微软拼音原 `OnKeyDown`/`OnKeyUp`，仅通过捕获的 `EditBufferClientTSF3*` 与 `CandidateClient*` 自主驱动预编辑（`_StartComposition`/`_UpdateText`/`_CompleteComposition`）与原生候选窗（`CandidateList::CreateCandidateList` + `SubmitCandidateList` + `Hide`）。支持 `a-z` 拼写、`Backspace`、`Esc`、`Enter`、空格及 `1`~`5` 选词上屏；非拼写键及快捷键直接 `put_Handled(0)` 放行给应用。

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
  $name: 开启全按键截停验证
  $description: 开启后在 OnKeyDown/OnKeyUp 中直接吞掉所有按键（put_Handled=1 且不调用原函数），验证是否彻底拦截输入
- insertCharOnIntercept: false
  $name: 截停按键时尝试上屏字符
  $description: 开启后，在截停按键时通过 _StartComposition + _UpdateText(L"测") + _CompleteComposition 验证直接上屏通道
- overrideCandidates: false
  $name: 开启原生候选窗覆盖与上屏验证
  $description: 按原生候选数量替换为 Rime测试1..N，按空格或 1-9 直接将对应的 Rime测试i 上屏
- standaloneBypass: false
  $name: 开启完全绕过原生引擎测试
  $description: 完全脱离微软拼音原生引擎（不调用原 OnKeyDown/OnKeyUp），自主驱动预编辑与原生候选窗（a-z 拼写、Backspace、Esc、Enter、空格/1-5 上屏）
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
    std::atomic<bool> insertCharOnIntercept{false};
    std::atomic<bool> overrideCandidates{false};
    std::atomic<bool> standaloneBypass{false};
};

ModSettings g_settings;

SRWLOCK g_bypassLock = SRWLOCK_INIT;
std::wstring g_bypassPreedit;
bool g_bypassSwallowedVks[256] = {};

void ResetBypassState() {
    AcquireSRWLockExclusive(&g_bypassLock);
    g_bypassPreedit.clear();
    ZeroMemory(g_bypassSwallowedVks, sizeof(g_bypassSwallowedVks));
    ReleaseSRWLockExclusive(&g_bypassLock);
}

void LoadSettings() {
    bool prevBypass = g_settings.standaloneBypass.load(std::memory_order_relaxed);
    bool nextBypass = Wh_GetIntSetting(L"standaloneBypass") != 0;

    g_settings.logKeys.store(Wh_GetIntSetting(L"logKeys") != 0, std::memory_order_relaxed);
    g_settings.logCandidates.store(Wh_GetIntSetting(L"logCandidates") != 0, std::memory_order_relaxed);
    g_settings.logEditBuffer.store(Wh_GetIntSetting(L"logEditBuffer") != 0, std::memory_order_relaxed);
    g_settings.interceptTestKey.store(Wh_GetIntSetting(L"interceptTestKey") != 0, std::memory_order_relaxed);
    g_settings.insertCharOnIntercept.store(Wh_GetIntSetting(L"insertCharOnIntercept") != 0, std::memory_order_relaxed);
    g_settings.overrideCandidates.store(Wh_GetIntSetting(L"overrideCandidates") != 0, std::memory_order_relaxed);
    g_settings.standaloneBypass.store(nextBypass, std::memory_order_relaxed);

    if (prevBypass && !nextBypass) {
        ResetBypassState();
    }

    Wh_Log(L"[Settings] logKeys=%d logCand=%d logEdit=%d interceptAll=%d insertChar=%d overrideCand=%d standaloneBypass=%d",
           g_settings.logKeys.load() ? 1 : 0,
           g_settings.logCandidates.load() ? 1 : 0,
           g_settings.logEditBuffer.load() ? 1 : 0,
           g_settings.interceptTestKey.load() ? 1 : 0,
           g_settings.insertCharOnIntercept.load() ? 1 : 0,
           g_settings.overrideCandidates.load() ? 1 : 0,
           g_settings.standaloneBypass.load() ? 1 : 0);
}

// -----------------------------------------------------------------------------
// Minimal COM / WinRT Helpers (no extra link dependencies)
// -----------------------------------------------------------------------------

SRWLOCK g_initLock = SRWLOCK_INIT;
std::atomic<bool> g_inputServiceHooked{false};
std::atomic<void*> g_activeEditBufferClient{nullptr};
std::atomic<void*> g_activeInputMethodPinyin{nullptr};
std::atomic<void*> g_activeCandidateClient{nullptr};
std::atomic<unsigned int> g_activeCandListType{0};
std::atomic<unsigned int> g_activeCandCount{0};
std::atomic<uint32_t> g_swallowedSelectVk{0};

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

using CandList_Create_t = HRESULT(__cdecl*)(void** ppList);
CandList_Create_t CandList_Create = nullptr;

using CandList_AddItem_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pItem);
CandList_AddItem_t CandList_AddItem = nullptr;

using CandList_Clear_t = HRESULT(WH_THISCALL*)(THIS_DECL);
CandList_Clear_t CandList_Clear = nullptr;

using CandList_GetCount_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int* pCount);
CandList_GetCount_t CandList_GetCount = nullptr;

using CandList_GetItem_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int index, void** ppItem);
CandList_GetItem_t CandList_GetItem = nullptr;

using CandList_SetCountPerPage_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int countPerPage);
CandList_SetCountPerPage_t CandList_SetCountPerPage = nullptr;

using EditBuf_InsertChar_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned short ch);
EditBuf_InsertChar_t EditBuf_InsertChar_Original = nullptr;

using EditBuf_StartComposition_t = HRESULT(WH_THISCALL*)(THIS_DECL);
EditBuf_StartComposition_t EditBuf_StartComposition_Original = nullptr;

using EditBuf_CompleteComposition_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA int options);
EditBuf_CompleteComposition_t EditBuf_CompleteComposition_Original = nullptr;

using EditBuf_UpdateText_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA const void* pPreedit, const void* pComposing);
EditBuf_UpdateText_t EditBuf_UpdateText_Original = nullptr;

// MSVC x64 std::wstring ABI (32 bytes, read-only view for _UpdateText)
struct MsvcWStringView {
    union {
        wchar_t buf[8];
        const wchar_t* ptr;
    };
    uint64_t size;
    uint64_t cap;
};

MsvcWStringView MakeMsvcWStringView(const wchar_t* text) {
    MsvcWStringView s{};
    size_t len = text ? wcslen(text) : 0;
    s.size = static_cast<uint64_t>(len);
    if (len < 8) {
        if (len > 0) {
            wmemcpy(s.buf, text, len);
        }
        s.buf[len] = L'\0';
        s.cap = 7;
    } else {
        s.ptr = text;
        s.cap = static_cast<uint64_t>(len);
    }
    return s;
}

void CommitTextViaEditBuffer(void* pEditBuf, const wchar_t* text) {
    if (!pEditBuf ||
        !EditBuf_StartComposition_Original ||
        !EditBuf_UpdateText_Original ||
        !EditBuf_CompleteComposition_Original) {
        Wh_Log(L"[INTERCEPT][Commit] skipped (pEditBuf=%p start=%d update=%d complete=%d)",
               pEditBuf,
               EditBuf_StartComposition_Original != nullptr,
               EditBuf_UpdateText_Original != nullptr,
               EditBuf_CompleteComposition_Original != nullptr);
        return;
    }
#ifdef _WIN64
    // Safety guard: _StartComposition requires [pEditBuf + 0x10] (ICoreTextEditBuffer*) != nullptr
    const auto* base = reinterpret_cast<const uint8_t*>(pEditBuf);
    void* pCoreEditBuf = *reinterpret_cast<void* const*>(base + 0x10);
    if (!pCoreEditBuf) {
        Wh_Log(L"[INTERCEPT][Commit] skipped (ICoreTextEditBuffer at +0x10 is null)");
        return;
    }

    // If a composition is already active ([pEditBuf + 0x18] != nullptr), replace it in-place;
    // otherwise start a new composition first.
    void* pCoreComp = *reinterpret_cast<void* const*>(base + 0x18);
    bool reusedComp = (pCoreComp != nullptr);
    HRESULT hrStart = S_OK;
    if (!reusedComp) {
        hrStart = EditBuf_StartComposition_Original(pEditBuf);
    }

    HRESULT hrUpdate = E_FAIL;
    HRESULT hrComplete = E_FAIL;
    if (SUCCEEDED(hrStart)) {
        MsvcWStringView sText = MakeMsvcWStringView(text);
        MsvcWStringView sEmpty = MakeMsvcWStringView(L"");
        hrUpdate = EditBuf_UpdateText_Original(pEditBuf, &sText, &sEmpty);
        hrComplete = EditBuf_CompleteComposition_Original(pEditBuf, 0);
    }
    Wh_Log(L"[INTERCEPT][Commit] pEditBuf=%p text='%s' reusedComp=%d start=0x%08lX update=0x%08lX complete=0x%08lX",
           pEditBuf,
           text ? text : L"",
           reusedComp ? 1 : 0,
           static_cast<unsigned long>(hrStart),
           static_cast<unsigned long>(hrUpdate),
           static_cast<unsigned long>(hrComplete));
#endif
}

using CandClient_Initialize_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pWinClient);
CandClient_Initialize_t CandClient_Initialize_Original = nullptr;

using CandClient_Uninitialize_t = HRESULT(WH_THISCALL*)(THIS_DECL);
CandClient_Uninitialize_t CandClient_Uninitialize_Original = nullptr;

using CandClient_SubmitCandidateList_t =
    HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pCandList, unsigned int listType, void* pHandler);
CandClient_SubmitCandidateList_t CandClient_SubmitCandidateList_Original = nullptr;

using CandClient_Hide_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA unsigned int listType);
CandClient_Hide_t CandClient_Hide_Original = nullptr;

using CandClient_HideAll_t = HRESULT(WH_THISCALL*)(THIS_DECL);
CandClient_HideAll_t CandClient_HideAll_Original = nullptr;

using ImPinyin_NotifyCompositionFinalized_t = HRESULT(WH_THISCALL*)(THIS_DECL);
ImPinyin_NotifyCompositionFinalized_t ImPinyin_NotifyCompositionFinalized = nullptr;

// Minimal static ICandidateUIHandler2 COM stub for standalone bypass mode.
// Avoids any dependency on MS Pinyin's native CandidateHandlerConversionPinyin.
struct DummyCandidateUIHandler2 {
    void** vtbl;
};

constexpr GUID kIidIUnknown = {
    0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

HRESULT STDMETHODCALLTYPE DummyHandler_QueryInterface(void* pThis, const GUID& riid, void** ppv) {
    if (!ppv) {
        return E_POINTER;
    }
    if (memcmp(&riid, &kIidIUnknown, sizeof(GUID)) == 0) {
        *ppv = pThis;
        return S_OK;
    }
    Wh_Log(L"[BYPASS][DummyHandler] QI unsupported {%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
           riid.Data1, riid.Data2, riid.Data3,
           riid.Data4[0], riid.Data4[1], riid.Data4[2], riid.Data4[3],
           riid.Data4[4], riid.Data4[5], riid.Data4[6], riid.Data4[7]);
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE DummyHandler_AddRef(void*) {
    return 1;
}

ULONG STDMETHODCALLTYPE DummyHandler_Release(void*) {
    return 1;
}

template <int Slot>
#ifdef _WIN64
HRESULT STDMETHODCALLTYPE DummyHandler_Stub(void* pThis, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
    Wh_Log(L"[BYPASS][DummyHandler] slot=%d this=%p a1=0x%llX a2=0x%llX a3=0x%llX",
           Slot,
           pThis,
           static_cast<unsigned long long>(a1),
           static_cast<unsigned long long>(a2),
           static_cast<unsigned long long>(a3));
    return S_OK;
}
#else
HRESULT STDMETHODCALLTYPE DummyHandler_Stub(void* pThis) {
    Wh_Log(L"[BYPASS][DummyHandler] slot=%d this=%p", Slot, pThis);
    return S_OK;
}
#endif

void HideStandaloneCandidates();
std::wstring MakeStandaloneCandidateText(unsigned int index1Based, const std::wstring& preedit);

// Verified from InputService.dll!ChxIME::CandidateHandlerConversionPinyin::`vftable'{for `ICandidateUIHandler2'}:
//   slot[5]: HRESULT OnCandidateItemSelected(unsigned int index, ICandidateList* pList, uint32_t selectType)
HRESULT STDMETHODCALLTYPE DummyHandler_OnCandidateItemSelected(
    void* pThis,
    unsigned int index,
    void* pList,
    uint32_t selectType) {
    Wh_Log(L"[BYPASS][MouseSelect] this=%p index=%u list=%p selectType=%u",
           pThis, index, pList, selectType);

    if (!g_settings.standaloneBypass.load(std::memory_order_relaxed)) {
        return S_OK;
    }

    std::wstring commitText;
    if (pList && CandList_GetItem && CandItem_GetDisplayStringRef) {
        void* pItem = nullptr;
        if (SUCCEEDED(CandList_GetItem(
#ifdef _WIN64
                pList,
#else
                pList, nullptr,
#endif
                index, &pItem)) && pItem) {
            const wchar_t* pszText = nullptr;
            if (SUCCEEDED(CandItem_GetDisplayStringRef(
#ifdef _WIN64
                    pItem,
#else
                    pItem, nullptr,
#endif
                    &pszText)) && pszText) {
                commitText = pszText;
            }
            ComRelease(pItem);
        }
    }

    std::wstring oldPreedit;
    AcquireSRWLockExclusive(&g_bypassLock);
    oldPreedit = std::move(g_bypassPreedit);
    g_bypassPreedit.clear();
    ZeroMemory(g_bypassSwallowedVks, sizeof(g_bypassSwallowedVks));
    ReleaseSRWLockExclusive(&g_bypassLock);

    if (commitText.empty() && !oldPreedit.empty()) {
        commitText = MakeStandaloneCandidateText(index + 1, oldPreedit);
    }

    if (!commitText.empty()) {
        void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);
        CommitTextViaEditBuffer(pEditBuf, commitText.c_str());
    }
    HideStandaloneCandidates();
    return S_OK;
}

void* g_dummyCandHandlerVtbl[] = {
    reinterpret_cast<void*>(&DummyHandler_QueryInterface),
    reinterpret_cast<void*>(&DummyHandler_AddRef),
    reinterpret_cast<void*>(&DummyHandler_Release),
    reinterpret_cast<void*>(&DummyHandler_Stub<3>),
    reinterpret_cast<void*>(&DummyHandler_Stub<4>),
    reinterpret_cast<void*>(&DummyHandler_OnCandidateItemSelected),
    reinterpret_cast<void*>(&DummyHandler_Stub<6>),
    reinterpret_cast<void*>(&DummyHandler_Stub<7>),
    reinterpret_cast<void*>(&DummyHandler_Stub<8>),
    reinterpret_cast<void*>(&DummyHandler_Stub<9>),
    reinterpret_cast<void*>(&DummyHandler_Stub<10>),
    reinterpret_cast<void*>(&DummyHandler_Stub<11>),
    reinterpret_cast<void*>(&DummyHandler_Stub<12>),
    reinterpret_cast<void*>(&DummyHandler_Stub<13>),
    reinterpret_cast<void*>(&DummyHandler_Stub<14>),
    reinterpret_cast<void*>(&DummyHandler_Stub<15>),
};

DummyCandidateUIHandler2 g_dummyCandHandler = {g_dummyCandHandlerVtbl};

void UpdatePreeditViaEditBuffer(void* pEditBuf, const wchar_t* preedit) {
    if (!pEditBuf ||
        !EditBuf_StartComposition_Original ||
        !EditBuf_UpdateText_Original) {
        Wh_Log(L"[BYPASS][Preedit] skipped (pEditBuf=%p start=%d update=%d)",
               pEditBuf,
               EditBuf_StartComposition_Original != nullptr,
               EditBuf_UpdateText_Original != nullptr);
        return;
    }
#ifdef _WIN64
    const auto* base = reinterpret_cast<const uint8_t*>(pEditBuf);
    void* pCoreEditBuf = *reinterpret_cast<void* const*>(base + 0x10);
    if (!pCoreEditBuf) {
        Wh_Log(L"[BYPASS][Preedit] skipped (ICoreTextEditBuffer at +0x10 is null)");
        return;
    }

    void* pCoreComp = *reinterpret_cast<void* const*>(base + 0x18);
    bool reusedComp = (pCoreComp != nullptr);
    HRESULT hrStart = S_OK;
    if (!reusedComp) {
        hrStart = EditBuf_StartComposition_Original(pEditBuf);
    }

    HRESULT hrUpdate = E_FAIL;
    if (SUCCEEDED(hrStart)) {
        // Put preedit into pComposing (2nd param) to render native underlined composition text.
        MsvcWStringView sEmpty = MakeMsvcWStringView(L"");
        MsvcWStringView sPreedit = MakeMsvcWStringView(preedit);
        hrUpdate = EditBuf_UpdateText_Original(pEditBuf, &sEmpty, &sPreedit);
    }
    Wh_Log(L"[BYPASS][Preedit] pEditBuf=%p preedit='%s' reusedComp=%d start=0x%08lX update=0x%08lX",
           pEditBuf,
           preedit ? preedit : L"",
           reusedComp ? 1 : 0,
           static_cast<unsigned long>(hrStart),
           static_cast<unsigned long>(hrUpdate));
#endif
}

void CancelCompositionViaEditBuffer(void* pEditBuf) {
    if (!pEditBuf || !EditBuf_CompleteComposition_Original) {
        return;
    }
#ifdef _WIN64
    const auto* base = reinterpret_cast<const uint8_t*>(pEditBuf);
    void* pCoreEditBuf = *reinterpret_cast<void* const*>(base + 0x10);
    void* pCoreComp = *reinterpret_cast<void* const*>(base + 0x18);
    if (!pCoreEditBuf || !pCoreComp) {
        return;
    }

    // Verified from InputService.dll!EditBufferClientTSF3::RefreshComposition:
    //   _UpdateText(L"", L"") returns early without clearing when combined text is empty.
    //   _CompleteComposition(2) discards/cancels the active composition without committing.
    HRESULT hrComplete = EditBuf_CompleteComposition_Original(pEditBuf, 2);
    Wh_Log(L"[BYPASS][Cancel] pEditBuf=%p complete(2)=0x%08lX",
           pEditBuf,
           static_cast<unsigned long>(hrComplete));
#endif
}

constexpr unsigned int kStandaloneCandCount = 5;

std::wstring MakeStandaloneCandidateText(unsigned int index1Based, const std::wstring& preedit) {
    return L"Rime旁路" + std::to_wstring(index1Based) + L":" + preedit;
}

void ShowStandaloneCandidates(const std::wstring& preedit) {
    void* pCandClient = g_activeCandidateClient.load(std::memory_order_acquire);
    if (!pCandClient ||
        !CandClient_SubmitCandidateList_Original ||
        !CandList_Create ||
        !CandItem_Create ||
        !CandItem_SetDisplayString ||
        !CandList_AddItem) {
        Wh_Log(L"[BYPASS][CandSubmit] skipped (client=%p submit=%d createList=%d createItem=%d setDisp=%d add=%d)",
               pCandClient,
               CandClient_SubmitCandidateList_Original != nullptr,
               CandList_Create != nullptr,
               CandItem_Create != nullptr,
               CandItem_SetDisplayString != nullptr,
               CandList_AddItem != nullptr);
        return;
    }

    void* pList = nullptr;
    HRESULT hrList = CandList_Create(&pList);
    if (FAILED(hrList) || !pList) {
        Wh_Log(L"[BYPASS][CandSubmit] CreateCandidateList failed hr=0x%08lX",
               static_cast<unsigned long>(hrList));
        return;
    }

    if (CandList_SetCountPerPage) {
        CandList_SetCountPerPage(
#ifdef _WIN64
            pList,
#else
            pList, nullptr,
#endif
            kStandaloneCandCount);
    }

    unsigned int added = 0;
    for (unsigned int i = 1; i <= kStandaloneCandCount; ++i) {
        void* pItem = nullptr;
        if (SUCCEEDED(CandItem_Create(&pItem)) && pItem) {
            std::wstring label = MakeStandaloneCandidateText(i, preedit);
            if (SUCCEEDED(CandItem_SetDisplayString(
#ifdef _WIN64
                    pItem,
#else
                    pItem, nullptr,
#endif
                    label.c_str())) &&
                SUCCEEDED(CandList_AddItem(
#ifdef _WIN64
                    pList,
#else
                    pList, nullptr,
#endif
                    pItem))) {
                ++added;
            }
            ComRelease(pItem);
        }
    }

    HRESULT hrSubmit = CandClient_SubmitCandidateList_Original(
#ifdef _WIN64
        pCandClient,
#else
        pCandClient, nullptr,
#endif
        pList,
        0,
        &g_dummyCandHandler);

    ComRelease(pList);

    Wh_Log(L"[BYPASS][CandSubmit] client=%p list=%p handler=%p items=%u hr=0x%08lX",
           pCandClient,
           pList,
           &g_dummyCandHandler,
           added,
           static_cast<unsigned long>(hrSubmit));
}

void HideStandaloneCandidates() {
    void* pCandClient = g_activeCandidateClient.load(std::memory_order_acquire);
    if (!pCandClient || !CandClient_Hide_Original) {
        return;
    }
    HRESULT hr = CandClient_Hide_Original(
#ifdef _WIN64
        pCandClient,
#else
        pCandClient, nullptr,
#endif
        0);
    Wh_Log(L"[BYPASS][CandHide] client=%p hr=0x%08lX",
           pCandClient,
           static_cast<unsigned long>(hr));
}

HRESULT HandleStandaloneKeyDown(void* pKeyEventArgs, const CoreKeyInfo& key) {
    if (!key.valid) {
        SetCoreTextKeyEventHandled(pKeyEventArgs, false);
        return S_OK;
    }

    bool ctrlOrAltOrWin =
        (GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
        (GetKeyState(VK_MENU) & 0x8000) != 0 ||
        (GetKeyState(VK_LWIN) & 0x8000) != 0 ||
        (GetKeyState(VK_RWIN) & 0x8000) != 0;
    bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (ctrlOrAltOrWin) {
        SetCoreTextKeyEventHandled(pKeyEventArgs, false);
        if (g_settings.logKeys.load(std::memory_order_relaxed)) {
            Wh_Log(L"[BYPASS][OnKeyDown] PASS (modifier) VK=0x%02X", key.virtualKey);
        }
        return S_OK;
    }

    enum class Action {
        PassThrough,
        UpdatePreedit,
        Cancel,
        CommitText,
    };

    Action action = Action::PassThrough;
    std::wstring snapshotPreedit;
    std::wstring commitText;

    AcquireSRWLockExclusive(&g_bypassLock);
    if (key.virtualKey >= 'A' && key.virtualKey <= 'Z' && !shiftDown) {
        g_bypassPreedit.push_back(static_cast<wchar_t>(L'a' + (key.virtualKey - 'A')));
        snapshotPreedit = g_bypassPreedit;
        action = Action::UpdatePreedit;
    } else if (!g_bypassPreedit.empty()) {
        if (key.virtualKey == VK_BACK) {
            g_bypassPreedit.pop_back();
            if (g_bypassPreedit.empty()) {
                action = Action::Cancel;
            } else {
                snapshotPreedit = g_bypassPreedit;
                action = Action::UpdatePreedit;
            }
        } else if (key.virtualKey == VK_ESCAPE) {
            g_bypassPreedit.clear();
            action = Action::Cancel;
        } else if (key.virtualKey == VK_RETURN) {
            commitText = g_bypassPreedit;
            g_bypassPreedit.clear();
            action = Action::CommitText;
        } else if (key.virtualKey == VK_SPACE) {
            commitText = MakeStandaloneCandidateText(1, g_bypassPreedit);
            g_bypassPreedit.clear();
            action = Action::CommitText;
        } else if (!shiftDown && key.virtualKey >= '1' && key.virtualKey <= ('0' + kStandaloneCandCount)) {
            unsigned int digit = key.virtualKey - '0';
            commitText = MakeStandaloneCandidateText(digit, g_bypassPreedit);
            g_bypassPreedit.clear();
            action = Action::CommitText;
        }
    }

    if (action != Action::PassThrough && key.virtualKey < 256) {
        g_bypassSwallowedVks[key.virtualKey] = true;
    }
    ReleaseSRWLockExclusive(&g_bypassLock);

    if (action == Action::PassThrough) {
        SetCoreTextKeyEventHandled(pKeyEventArgs, false);
        if (g_settings.logKeys.load(std::memory_order_relaxed)) {
            Wh_Log(L"[BYPASS][OnKeyDown] PASS VK=0x%02X text='%s' (native engine skipped)",
                   key.virtualKey,
                   key.unicode.c_str());
        }
        return S_OK;
    }

    SetCoreTextKeyEventHandled(pKeyEventArgs, true);
    void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);

    switch (action) {
        case Action::UpdatePreedit:
            UpdatePreeditViaEditBuffer(pEditBuf, snapshotPreedit.c_str());
            ShowStandaloneCandidates(snapshotPreedit);
            break;
        case Action::Cancel:
            CancelCompositionViaEditBuffer(pEditBuf);
            HideStandaloneCandidates();
            break;
        case Action::CommitText:
            CommitTextViaEditBuffer(pEditBuf, commitText.c_str());
            HideStandaloneCandidates();
            break;
        case Action::PassThrough:
            break;
    }

    if (g_settings.logKeys.load(std::memory_order_relaxed)) {
        Wh_Log(L"[BYPASS][OnKeyDown] HANDLED VK=0x%02X action=%d preedit='%s' commit='%s'",
               key.virtualKey,
               static_cast<int>(action),
               snapshotPreedit.c_str(),
               commitText.c_str());
    }
    return S_OK;
}

HRESULT HandleStandaloneKeyUp(void* pKeyEventArgs, const CoreKeyInfo& key) {
    bool swallowed = false;
    if (key.valid && key.virtualKey < 256) {
        AcquireSRWLockExclusive(&g_bypassLock);
        swallowed = g_bypassSwallowedVks[key.virtualKey];
        g_bypassSwallowedVks[key.virtualKey] = false;
        ReleaseSRWLockExclusive(&g_bypassLock);
    }

    SetCoreTextKeyEventHandled(pKeyEventArgs, swallowed);
    if (g_settings.logKeys.load(std::memory_order_relaxed)) {
        Wh_Log(L"[BYPASS][OnKeyUp]   VK=0x%02X handled=%d (native engine skipped)",
               key.virtualKey,
               swallowed ? 1 : 0);
    }
    return S_OK;
}

// -----------------------------------------------------------------------------
// 1. Key Pipeline Hooks
// -----------------------------------------------------------------------------

using Host_OnKeyDown_t = HRESULT(WH_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs);
Host_OnKeyDown_t Host_OnKeyDown_Original = nullptr;

HRESULT WH_THISCALL Host_OnKeyDown_Hook(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs) {
    CoreKeyInfo before = ReadCoreTextKeyEventArgs(pKeyEventArgs);

    if (g_settings.interceptTestKey.load(std::memory_order_relaxed)) {
        bool putOk = SetCoreTextKeyEventHandled(pKeyEventArgs, true);
        Wh_Log(L"[INTERCEPT][OnKeyDown] SWALLOWED VK=0x%02X text='%s' put_Handled(1)=%d",
               before.virtualKey,
               before.unicode.c_str(),
               putOk ? 1 : 0);

        if (g_settings.insertCharOnIntercept.load(std::memory_order_relaxed)) {
            void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);
            CommitTextViaEditBuffer(pEditBuf, L"测");
        }
        return S_OK;
    }

    if (g_settings.standaloneBypass.load(std::memory_order_relaxed)) {
        return HandleStandaloneKeyDown(pKeyEventArgs, before);
    }

    // When overrideCandidates is active and custom candidates are visible,
    // intercept Space (candidate #1) and digits 1..9 (candidate #1..#9) to commit "Rime测试i".
    if (g_settings.overrideCandidates.load(std::memory_order_relaxed) && before.valid) {
        unsigned int activeCount = g_activeCandCount.load(std::memory_order_acquire);
        bool noModifiers =
            (GetKeyState(VK_CONTROL) & 0x8000) == 0 &&
            (GetKeyState(VK_MENU) & 0x8000) == 0 &&
            (GetKeyState(VK_SHIFT) & 0x8000) == 0;
        if (activeCount > 0 && noModifiers) {
            unsigned int pickIndex = 0;
            if (before.virtualKey == VK_SPACE) {
                pickIndex = 1;
            } else if (before.virtualKey >= '1' && before.virtualKey <= '9') {
                unsigned int digit = before.virtualKey - '0';
                if (digit <= activeCount) {
                    pickIndex = digit;
                }
            }

            if (pickIndex > 0) {
                SetCoreTextKeyEventHandled(pKeyEventArgs, true);
                g_swallowedSelectVk.store(before.virtualKey, std::memory_order_release);

                std::wstring chosen = L"Rime测试" + std::to_wstring(pickIndex);
                void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);
                CommitTextViaEditBuffer(pEditBuf, chosen.c_str());

                void* pImPinyin = g_activeInputMethodPinyin.load(std::memory_order_acquire);
                if (pImPinyin && ImPinyin_NotifyCompositionFinalized) {
                    HRESULT hrFin = ImPinyin_NotifyCompositionFinalized(
#ifdef _WIN64
                        pImPinyin
#else
                        pImPinyin, nullptr
#endif
                    );
                    Wh_Log(L"[OVERRIDE][Finalize] pImPinyin=%p NotifyCompositionFinalized hr=0x%08lX",
                           pImPinyin,
                           static_cast<unsigned long>(hrFin));
                }

                void* pCandClient = g_activeCandidateClient.load(std::memory_order_acquire);
                unsigned int listType = g_activeCandListType.load(std::memory_order_acquire);
                g_activeCandCount.store(0, std::memory_order_release);
                if (pCandClient && CandClient_Hide_Original) {
                    CandClient_Hide_Original(
#ifdef _WIN64
                        pCandClient,
#else
                        pCandClient, nullptr,
#endif
                        listType);
                }

                Wh_Log(L"[OVERRIDE][Select] VK=0x%02X -> committed '%s' (activeCount=%u)",
                       before.virtualKey,
                       chosen.c_str(),
                       activeCount);
                return S_OK;
            }
        }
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

    if (g_settings.interceptTestKey.load(std::memory_order_relaxed)) {
        bool putOk = SetCoreTextKeyEventHandled(pKeyEventArgs, true);
        Wh_Log(L"[INTERCEPT][OnKeyUp] SWALLOWED VK=0x%02X put_Handled(1)=%d",
               before.virtualKey,
               putOk ? 1 : 0);
        return S_OK;
    }

    if (g_settings.standaloneBypass.load(std::memory_order_relaxed)) {
        return HandleStandaloneKeyUp(pKeyEventArgs, before);
    }

    if (before.valid && before.virtualKey != 0) {
        uint32_t expected = before.virtualKey;
        if (g_swallowedSelectVk.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) {
            SetCoreTextKeyEventHandled(pKeyEventArgs, true);
            return S_OK;
        }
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
    g_activeInputMethodPinyin.store(pThis, std::memory_order_release);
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
    if (g_settings.standaloneBypass.load(std::memory_order_relaxed)) {
        bool hadPreedit = false;
        AcquireSRWLockExclusive(&g_bypassLock);
        hadPreedit = !g_bypassPreedit.empty();
        g_bypassPreedit.clear();
        ZeroMemory(g_bypassSwallowedVks, sizeof(g_bypassSwallowedVks));
        ReleaseSRWLockExclusive(&g_bypassLock);
        if (hadPreedit) {
            HideStandaloneCandidates();
        }
    }
    g_activeEditBufferClient.store(nullptr, std::memory_order_release);
    g_activeInputMethodPinyin.store(nullptr, std::memory_order_release);
    g_activeCandCount.store(0, std::memory_order_release);
    g_swallowedSelectVk.store(0, std::memory_order_release);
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

HRESULT WH_THISCALL EditBuf_StartComposition_Hook(THIS_DECL) {
    HRESULT hr = EditBuf_StartComposition_Original(THIS_PASS);
    if (g_settings.logEditBuffer.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Edit] _StartComposition client=%p hr=0x%08lX",
               pThis, static_cast<unsigned long>(hr));
    }
    return hr;
}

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

HRESULT WH_THISCALL CandClient_Initialize_Hook(THIS_DECL_COMMA void* pWinClient) {
    g_activeCandidateClient.store(pThis, std::memory_order_release);
    HRESULT hr = CandClient_Initialize_Original(THIS_PASS_COMMA pWinClient);
    if (g_settings.logCandidates.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Cand][Init] client=%p winClient=%p hr=0x%08lX",
               pThis, pWinClient, static_cast<unsigned long>(hr));
    }
    return hr;
}

HRESULT WH_THISCALL CandClient_Uninitialize_Hook(THIS_DECL) {
    void* expected = pThis;
    g_activeCandidateClient.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    HRESULT hr = CandClient_Uninitialize_Original(THIS_PASS);
    if (g_settings.logCandidates.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Cand][Uninit] client=%p hr=0x%08lX",
               pThis, static_cast<unsigned long>(hr));
    }
    return hr;
}

HRESULT WH_THISCALL CandClient_HideAll_Hook(THIS_DECL) {
    if (!g_activeCandidateClient.load(std::memory_order_acquire)) {
        g_activeCandidateClient.store(pThis, std::memory_order_release);
    }
    HRESULT hr = CandClient_HideAll_Original(THIS_PASS);
    if (g_settings.logCandidates.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Cand][HideAll] client=%p hr=0x%08lX",
               pThis, static_cast<unsigned long>(hr));
    }
    return hr;
}

HRESULT WH_THISCALL CandClient_SubmitCandidateList_Hook(
    THIS_DECL_COMMA void* pCandList,
    unsigned int listType,
    void* pHandler) {
    g_activeCandidateClient.store(pThis, std::memory_order_release);

    if (g_settings.logCandidates.load(std::memory_order_relaxed)) {
        unsigned int count = 0;
        std::wstring preview = FormatCandidatePreview(pCandList, &count);
        Wh_Log(L"[Cand][Submit] client=%p list=%p type=%u handler=%p count=%u items=[%s]",
               pThis, pCandList, listType, pHandler, count, preview.c_str());
    }

    if (g_settings.overrideCandidates.load(std::memory_order_relaxed) &&
        pCandList &&
        CandList_GetCount &&
        CandList_Clear &&
        CandItem_Create &&
        CandItem_SetDisplayString &&
        CandList_AddItem) {
        unsigned int nativeCount = 0;
        HRESULT hrCnt = CandList_GetCount(
#ifdef _WIN64
            pCandList,
#else
            pCandList, nullptr,
#endif
            &nativeCount);

        if (SUCCEEDED(hrCnt) && nativeCount > 0) {
            HRESULT hrClear = CandList_Clear(
#ifdef _WIN64
                pCandList
#else
                pCandList, nullptr
#endif
            );
            if (SUCCEEDED(hrClear)) {
                unsigned int added = 0;
                for (unsigned int i = 1; i <= nativeCount; ++i) {
                    void* pNewItem = nullptr;
                    if (SUCCEEDED(CandItem_Create(&pNewItem)) && pNewItem) {
                        std::wstring label = L"Rime测试" + std::to_wstring(i);
                        if (SUCCEEDED(CandItem_SetDisplayString(
#ifdef _WIN64
                                pNewItem,
#else
                                pNewItem, nullptr,
#endif
                                label.c_str())) &&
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
                g_activeCandidateClient.store(pThis, std::memory_order_release);
                g_activeCandListType.store(listType, std::memory_order_release);
                g_activeCandCount.store(added, std::memory_order_release);
                Wh_Log(L"[OVERRIDE][Submit] Replaced %u native candidates with %u custom items (Rime测试1..%u)",
                       nativeCount, added, added);
            } else {
                Wh_Log(L"[OVERRIDE][Submit] CandidateList::Clear failed hr=0x%08lX",
                       static_cast<unsigned long>(hrClear));
            }
        } else {
            g_activeCandCount.store(0, std::memory_order_release);
        }
    }

    return CandClient_SubmitCandidateList_Original(THIS_PASS_COMMA pCandList, listType, pHandler);
}

HRESULT WH_THISCALL CandClient_Hide_Hook(THIS_DECL_COMMA unsigned int listType) {
    if (!g_activeCandidateClient.load(std::memory_order_acquire)) {
        g_activeCandidateClient.store(pThis, std::memory_order_release);
    }
    g_activeCandCount.store(0, std::memory_order_release);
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
                LR"(public: virtual long __cdecl ChxIME::InputMethodPinyin::NotifyCompositionFinalized(void))",
            },
            &ImPinyin_NotifyCompositionFinalized,
            static_cast<ImPinyin_NotifyCompositionFinalized_t>(nullptr),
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
                LR"(private: long __cdecl ChxIME::EditBufferClientTSF3::_UpdateText(class std::basic_string<unsigned short,struct std::char_traits<unsigned short>,class std::allocator<unsigned short> > const &,class std::basic_string<unsigned short,struct std::char_traits<unsigned short>,class std::allocator<unsigned short> > const &))",
            },
            &EditBuf_UpdateText_Original,
            static_cast<EditBuf_UpdateText_t>(nullptr),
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
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::Initialize(class ICandidateWindowClient *))",
            },
            &CandClient_Initialize_Original,
            CandClient_Initialize_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::Uninitialize(void))",
            },
            &CandClient_Uninitialize_Original,
            CandClient_Uninitialize_Hook,
            true,
        },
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
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::HideAll(void))",
            },
            &CandClient_HideAll_Original,
            CandClient_HideAll_Hook,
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
                LR"(public: static long __cdecl ChxIME::CandidateList::CreateCandidateList(struct ICandidateList * *))",
                LR"(public: static long __cdecl ChxIME::CandidateList::CreateCandidateList(struct ICandidateList **))",
            },
            &CandList_Create,
            static_cast<CandList_Create_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateList::SetCountPerPage(unsigned int))",
            },
            &CandList_SetCountPerPage,
            static_cast<CandList_SetCountPerPage_t>(nullptr),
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
    Wh_Log(L"[Init] Keys: OnKeyDown=%d OnKeyUp=%d ToStrEvt=%d ProcStrKey=%d NotifyFin=%d VKeyPinyin=%d",
           Host_OnKeyDown_Original != nullptr,
           Host_OnKeyUp_Original != nullptr,
           Host_ToStringKeyEvent_Original != nullptr,
           ImPinyin_ProcessStringKey_Original != nullptr,
           ImPinyin_NotifyCompositionFinalized != nullptr,
           VKeyPinyin_HandleStringKey_Original != nullptr);
    Wh_Log(L"[Init] Edit: FocusIn=%d FocusOut=%d SetBuf=%d StartComp=%d UpdateText=%d CompleteComp=%d RefreshComp=%d InsertChar=%d",
           Host_OnFocusEntered_Original != nullptr,
           Host_OnFocusRemoved_Original != nullptr,
           EditBuf_SetEditBuffer_Original != nullptr,
           EditBuf_StartComposition_Original != nullptr,
           EditBuf_UpdateText_Original != nullptr,
           EditBuf_CompleteComposition_Original != nullptr,
           EditBuf_RefreshComposition_Original != nullptr,
           EditBuf_InsertChar_Original != nullptr);
    Wh_Log(L"[Init] Cand: Init=%d Uninit=%d Submit=%d Hide=%d HideAll=%d HandleEvt=%d | Helpers: CreateList=%d SetPerPage=%d CreateItem=%d SetDisp=%d GetDisp=%d Add=%d Clear=%d GetCnt=%d GetItem=%d",
           CandClient_Initialize_Original != nullptr,
           CandClient_Uninitialize_Original != nullptr,
           CandClient_SubmitCandidateList_Original != nullptr,
           CandClient_Hide_Original != nullptr,
           CandClient_HideAll_Original != nullptr,
           CandClient_HandleEvent_Original != nullptr,
           CandList_Create != nullptr,
           CandList_SetCountPerPage != nullptr,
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
