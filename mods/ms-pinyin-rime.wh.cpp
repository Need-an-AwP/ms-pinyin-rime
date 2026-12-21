// ==WindhawkMod==
// @id              ms-pinyin-rime
// @name            微软拼音 Rime 前端外壳 (MS Pinyin Rime Frontend)
// @description     注入 ctfmon.exe (InputService.dll)，绕过微软拼音原生引擎，通过本机 Named Pipe 接入 ms-pinyin-rime-bridge (librime/雾凇词库) 并驱动原生 Win11 候选窗与 TSF3 上屏
// @version         0.1.0
// @author          You
// @include         ctfmon.exe
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# 微软拼音 Rime 前端外壳 (`ms-pinyin-rime`)

本 Mod 仅注入系统输入服务进程 `ctfmon.exe`（`InputService.dll`），作为极薄前端壳子：
- 拦截 `InputMethodHostTSF3::OnKeyDown` / `OnKeyUp`，将按键转发给隔离进程中的后端 Tool Mod `ms-pinyin-rime-bridge`（`\\.\pipe\ms-pinyin-rime`）。
- 收到 Rime 返回的上屏文本、预编辑串与候选词后，直接驱动 `EditBufferClientTSF3` 与 Win11 原生 `CandidateClient` 渲染候选框，并支持鼠标点击选词。
- **优雅降级（Fail-Open）**：若后端未启动、崩溃或单次请求超时（默认 `150ms`），自动静默放行给原生微软拼音，永不锁死键盘。

## 使用方法
1. 先安装并启用后端 Mod `ms-pinyin-rime-bridge`。
2. 在 Windhawk 中新建 Mod，粘贴本文件并编译启用。
3. 在任务管理器中结束 **`CTF 加载程序`（`ctfmon.exe`）**，等待系统自动重启完成注入。
4. 切换到微软拼音中文模式即可直接体验雾凇词库。
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- enabled: true
  $name: 启用 Rime 接管
  $description: 关闭后立即直通原生微软拼音，无需重启 ctfmon.exe
- pipeTimeoutMs: 150
  $name: 后端通信超时阈值 (毫秒)
  $description: 超过该时间未收到后端响应时自动熔断并降级回原生微软拼音
- showComments: true
  $name: 显示候选词附注 (Comment)
  $description: 若 Rime 候选带 comment（如错音错字提示、反查注音），拼接显示在候选文本后
- logVerbose: false
  $name: 记录详细调试日志
  $description: 调试用，日常使用建议关闭
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <windows.h>
#include <winstring.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

// ==SharedIpcProtocol==
namespace SharedIpc {

inline std::wstring GetBridgePipeName() {
    DWORD sessionId = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
    return L"\\\\.\\pipe\\ms-pinyin-rime-s" + std::to_wstring(sessionId);
}

constexpr uint32_t kProtoMagic = 0x52494D45;  // 'RIME'
constexpr uint32_t kProtoVersion = 1;

enum class ReqOp : uint32_t {
    Key = 2,
    Select = 3,
    Clear = 4,
    SetPageSize = 6,
    Highlight = 7,
    LoadMore = 8,
    SyncOptions = 9,
    ChangePage = 10,
    SelectChar = 11,
};

enum OptionBits : uint32_t {
    kOptTraditional = 1u << 0,
    kOptAsciiPunct = 1u << 1,
    kOptFullShape = 1u << 2,
};

enum RespFlags : uint32_t {
    kRespHandled = 1u << 0,
    kRespComposing = 1u << 1,
    kRespLastPage = 1u << 3,
    kRespReady = 1u << 4,
};

#pragma pack(push, 1)
struct BridgeRequest {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t arg1;
    uint32_t arg2;
    uint32_t arg3;
};

struct BridgeResponseHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    int32_t pageNo;
    int32_t pageSize;
    int32_t highlighted;
    int32_t caretPos;
    uint32_t candCount;
    uint32_t commitBytes;
    uint32_t preeditBytes;
};

struct BridgeCandHeader {
    uint32_t textBytes;
    uint32_t commentBytes;
};
#pragma pack(pop)

}  // namespace SharedIpc
// ==/SharedIpcProtocol==

namespace {

using namespace SharedIpc;

#ifdef _WIN64
#define IME_THISCALL __cdecl
#define THIS_DECL void* pThis
#define THIS_DECL_COMMA void* pThis,
#define THIS_PASS pThis
#define THIS_PASS_COMMA pThis,
#else
#define IME_THISCALL __fastcall
#define THIS_DECL void* pThis, void*
#define THIS_DECL_COMMA void* pThis, void*,
#define THIS_PASS pThis, nullptr
#define THIS_PASS_COMMA pThis, nullptr,
#endif

struct ParsedCandidate {
    std::wstring text;
    std::wstring comment;
};

struct ParsedResponse {
    bool valid = false;
    bool handled = false;
    bool isComposing = false;
    bool isLastPage = false;
    bool isReady = false;
    int32_t pageNo = 0;
    int32_t pageSize = 5;
    int32_t highlighted = 0;
    int32_t caretPos = 0;
    std::wstring commit;
    std::wstring preedit;
    std::vector<ParsedCandidate> candidates;
};

// =============================================================================
// Settings & Global State
// =============================================================================

struct FrontendSettings {
    std::atomic<bool> enabled{true};
    std::atomic<uint32_t> pipeTimeoutMs{150};
    std::atomic<bool> showComments{true};
    std::atomic<bool> logVerbose{false};
};

FrontendSettings g_settings;

void LoadSettings() {
    g_settings.enabled.store(Wh_GetIntSetting(L"enabled") != 0, std::memory_order_relaxed);
    int timeout = Wh_GetIntSetting(L"pipeTimeoutMs");
    if (timeout < 20) {
        timeout = 20;
    } else if (timeout > 2000) {
        timeout = 2000;
    }
    g_settings.pipeTimeoutMs.store(static_cast<uint32_t>(timeout), std::memory_order_relaxed);
    g_settings.showComments.store(Wh_GetIntSetting(L"showComments") != 0, std::memory_order_relaxed);
    g_settings.logVerbose.store(Wh_GetIntSetting(L"logVerbose") != 0, std::memory_order_relaxed);

    Wh_Log(L"[Settings] enabled=%d timeoutMs=%u comments=%d verbose=%d",
           g_settings.enabled.load() ? 1 : 0,
           g_settings.pipeTimeoutMs.load(),
           g_settings.showComments.load() ? 1 : 0,
           g_settings.logVerbose.load() ? 1 : 0);
}

SRWLOCK g_initLock = SRWLOCK_INIT;
std::atomic<bool> g_inputServiceHooked{false};
std::atomic<void*> g_activeEditBufferClient{nullptr};
std::atomic<void*> g_activeCandidateClient{nullptr};
SRWLOCK g_nativeHandlerLock = SRWLOCK_INIT;
void* g_nativeCandHandler = nullptr;

SRWLOCK g_stateLock = SRWLOCK_INIT;
std::atomic<bool> g_isComposing{false};
std::atomic<bool> g_asciiMode{false};
bool g_swallowedVks[256] = {};
std::wstring g_lastPreedit;

SRWLOCK g_pipeLock = SRWLOCK_INIT;
HANDLE g_hPipe = INVALID_HANDLE_VALUE;
HANDLE g_hPipeIoEvent = nullptr;
ULONGLONG g_reconnectAfterTick = 0;

std::atomic<uint32_t> g_desiredPageSize{0};
std::atomic<uint32_t> g_syncedPageSize{0};
std::atomic<int32_t> g_desiredTraditional{-1};
std::atomic<int32_t> g_syncedTraditional{-1};
std::atomic<int32_t> g_desiredAsciiPunct{-1};
std::atomic<int32_t> g_syncedAsciiPunct{-1};
std::atomic<int32_t> g_desiredFullShape{-1};
std::atomic<int32_t> g_syncedFullShape{-1};

enum PagingKeyBits : uint32_t {
    kPagingMinusEqual = 1u << 0,      // - / =  (nibble 0x0F00 == 0)
    kPagingCommaPeriod = 1u << 1,     // , / .  (nibble 0x00F0 == 0)
    kPagingSquareBrackets = 1u << 2,  // [ / ]  (nibble 0x000F == 0)
};

std::atomic<uint32_t> g_nativePagingKeys{kPagingMinusEqual};
std::atomic<uint32_t> g_nativePhraseCharMode{0};  // 0=off, 1=-/=, 2=[/]
std::atomic<void*> g_activeProcessorContext{nullptr};
std::atomic<uint32_t> g_lastSubmittedCandCount{0};
std::atomic<uint32_t> g_lastSubmittedPageSize{5};
std::atomic<int32_t> g_lastHighlightedIndex{-1};
std::atomic<bool> g_lastCandListExhausted{true};
std::atomic<bool> g_isSubmittingCandList{false};

// =============================================================================
// String & COM Helpers
// =============================================================================

std::wstring Utf8BytesToWide(const uint8_t* data, size_t len) {
    if (!data || len == 0) {
        return {};
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data),
                                   static_cast<int>(len), nullptr, 0);
    if (wlen <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data),
                        static_cast<int>(len), out.data(), wlen);
    return out;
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

inline ULONG ComAddRef(void* pObj) {
    if (!pObj) {
        return 0;
    }
    void** vtbl = *reinterpret_cast<void***>(pObj);
    if (!vtbl || !vtbl[1]) {
        return 0;
    }
    using AddRef_t = ULONG(WINAPI*)(void*);
    return reinterpret_cast<AddRef_t>(vtbl[1])(pObj);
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
            void* hstr = nullptr;
            if (SUCCEEDED(reinterpret_cast<GetHstr_t>(keyVtbl[9])(pKey, &hstr)) && hstr) {
                UINT32 len = 0;
                PCWSTR raw = WindowsGetStringRawBuffer(reinterpret_cast<HSTRING>(hstr), &len);
                if (raw && len > 0) {
                    info.unicode.assign(raw, len);
                }
                WindowsDeleteString(reinterpret_cast<HSTRING>(hstr));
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

// Query modifier state from ICoreTextInputMethodContext::GetKeyState (vtbl[17], +0x88),
// matching ChxIME::InputMethodHostTSF3::CheckKeyStatus. Win32 GetKeyState() reads ctfmon's
// own thread queue, which does not receive WM_KEYDOWN from foreground apps over TSF3 RPC.
bool QueryCoreTextKeyState(void* pContext, uint32_t vk, uint32_t& outState) {
    outState = 0;
    if (!pContext) {
        return false;
    }
    void** ctxVtbl = *reinterpret_cast<void***>(pContext);
    if (!ctxVtbl || !ctxVtbl[17]) {
        return false;
    }
    using GetKeyState_t = HRESULT(WINAPI*)(void*, uint32_t, uint32_t*);
    return SUCCEEDED(reinterpret_cast<GetKeyState_t>(ctxVtbl[17])(pContext, vk, &outState));
}

bool IsContextKeyDown(void* pContext, uint32_t vk) {
    uint32_t state = 0;
    if (QueryCoreTextKeyState(pContext, vk, state)) {
        return (state & 0x1u) != 0;  // CoreVirtualKeyStates::Down
    }
    return (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
}

bool IsContextKeyLocked(void* pContext, uint32_t vk) {
    uint32_t state = 0;
    if (QueryCoreTextKeyState(pContext, vk, state)) {
        return (state & 0x2u) != 0;  // CoreVirtualKeyStates::Locked
    }
    return (GetKeyState(static_cast<int>(vk)) & 1) != 0;
}

// =============================================================================
// Named Pipe Client (Overlapped + Timeout + Fail-Open Backoff)
// =============================================================================

void ClosePipeLocked(bool withBackoff) {
    if (g_hPipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_hPipe);
        g_hPipe = INVALID_HANDLE_VALUE;
    }
    if (withBackoff) {
        g_reconnectAfterTick = GetTickCount64() + 1000;
    }
}

bool GetProcessUserSidBytes(HANDLE hProcess, std::vector<uint8_t>& outBuf) {
    outBuf.clear();
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(hProcess, TOKEN_QUERY, &hToken)) {
        return false;
    }
    DWORD needed = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(hToken);
        return false;
    }
    outBuf.resize(needed);
    BOOL ok = GetTokenInformation(hToken, TokenUser, outBuf.data(), needed, &needed);
    CloseHandle(hToken);
    if (!ok) {
        outBuf.clear();
        return false;
    }
    return true;
}

bool VerifyPipeServerIdentity(HANDLE hPipe) {
    using GetNamedPipeServerProcessId_t = BOOL(WINAPI*)(HANDLE, PULONG);
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pGetNamedPipeServerProcessId =
        hKernel32 ? reinterpret_cast<GetNamedPipeServerProcessId_t>(
                        GetProcAddress(hKernel32, "GetNamedPipeServerProcessId"))
                  : nullptr;
    if (!pGetNamedPipeServerProcessId) {
        return false;
    }

    ULONG serverPid = 0;
    if (!pGetNamedPipeServerProcessId(hPipe, &serverPid) || serverPid == 0) {
        return false;
    }

    DWORD mySession = 0;
    DWORD serverSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &mySession) ||
        !ProcessIdToSessionId(serverPid, &serverSession) ||
        mySession != serverSession) {
        return false;
    }

    HANDLE hServerProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, serverPid);
    if (!hServerProc) {
        return false;
    }

    std::vector<uint8_t> myUserBuf;
    std::vector<uint8_t> serverUserBuf;
    bool ok = GetProcessUserSidBytes(GetCurrentProcess(), myUserBuf) &&
              GetProcessUserSidBytes(hServerProc, serverUserBuf);
    CloseHandle(hServerProc);

    if (!ok) {
        return false;
    }

    const auto* myUser = reinterpret_cast<const TOKEN_USER*>(myUserBuf.data());
    const auto* serverUser = reinterpret_cast<const TOKEN_USER*>(serverUserBuf.data());
    return EqualSid(myUser->User.Sid, serverUser->User.Sid) != FALSE;
}

bool EnsurePipeConnectedLocked() {
    if (g_hPipe != INVALID_HANDLE_VALUE) {
        return true;
    }
    ULONGLONG now = GetTickCount64();
    if (now < g_reconnectAfterTick) {
        return false;
    }

    if (!g_hPipeIoEvent) {
        g_hPipeIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_hPipeIoEvent) {
            return false;
        }
    }

    std::wstring pipeName = GetBridgePipeName();
    HANDLE h = CreateFileW(
        pipeName.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
        nullptr);

    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (g_settings.logVerbose.load(std::memory_order_relaxed)) {
            Wh_Log(L"[Pipe] Connect failed err=%lu (fail-open to native)", err);
        }
        g_reconnectAfterTick = now + 1000;
        return false;
    }

    if (!VerifyPipeServerIdentity(h)) {
        Wh_Log(L"[Pipe] Server identity verification failed, rejecting pipe");
        CloseHandle(h);
        g_reconnectAfterTick = now + 1000;
        return false;
    }

    g_hPipe = h;
    g_syncedPageSize.store(0, std::memory_order_release);
    g_syncedTraditional.store(-1, std::memory_order_release);
    g_syncedAsciiPunct.store(-1, std::memory_order_release);
    g_syncedFullShape.store(-1, std::memory_order_release);
    Wh_Log(L"[Pipe] Connected to %s", pipeName.c_str());
    return true;
}

bool PipeReadExactTimedLocked(void* dst, DWORD len, DWORD timeoutMs) {
    auto* ptr = reinterpret_cast<uint8_t*>(dst);
    DWORD total = 0;
    ULONGLONG deadline = GetTickCount64() + timeoutMs;

    while (total < len) {
        ULONGLONG now = GetTickCount64();
        DWORD rem = (now < deadline) ? static_cast<DWORD>(deadline - now) : 0;
        if (rem == 0) {
            return false;
        }

        ResetEvent(g_hPipeIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = g_hPipeIoEvent;
        DWORD got = 0;
        BOOL ok = ReadFile(g_hPipe, ptr + total, len - total, &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD wr = WaitForSingleObject(g_hPipeIoEvent, rem);
                if (wr != WAIT_OBJECT_0) {
                    CancelIoEx(g_hPipe, &ov);
                    DWORD cancelled = 0;
                    GetOverlappedResult(g_hPipe, &ov, &cancelled, TRUE);
                    return false;
                }
                if (!GetOverlappedResult(g_hPipe, &ov, &got, FALSE)) {
                    return false;
                }
            } else {
                return false;
            }
        }
        if (got == 0) {
            return false;
        }
        total += got;
    }
    return true;
}

bool PipeWriteExactTimedLocked(const void* src, DWORD len, DWORD timeoutMs) {
    const auto* ptr = reinterpret_cast<const uint8_t*>(src);
    DWORD total = 0;
    ULONGLONG deadline = GetTickCount64() + timeoutMs;

    while (total < len) {
        ULONGLONG now = GetTickCount64();
        DWORD rem = (now < deadline) ? static_cast<DWORD>(deadline - now) : 0;
        if (rem == 0) {
            return false;
        }

        ResetEvent(g_hPipeIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = g_hPipeIoEvent;
        DWORD written = 0;
        BOOL ok = WriteFile(g_hPipe, ptr + total, len - total, &written, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                DWORD wr = WaitForSingleObject(g_hPipeIoEvent, rem);
                if (wr != WAIT_OBJECT_0) {
                    CancelIoEx(g_hPipe, &ov);
                    DWORD cancelled = 0;
                    GetOverlappedResult(g_hPipe, &ov, &cancelled, TRUE);
                    return false;
                }
                if (!GetOverlappedResult(g_hPipe, &ov, &written, FALSE)) {
                    return false;
                }
            } else {
                return false;
            }
        }
        if (written == 0) {
            return false;
        }
        total += written;
    }
    return true;
}

bool ParseResponseBuffer(const std::vector<uint8_t>& buf, ParsedResponse& out) {
    if (buf.size() < sizeof(BridgeResponseHeader)) {
        return false;
    }
    BridgeResponseHeader hdr{};
    memcpy(&hdr, buf.data(), sizeof(hdr));
    if (hdr.magic != kProtoMagic || hdr.version != kProtoVersion) {
        return false;
    }

    size_t pos = sizeof(hdr);
    if (pos + hdr.commitBytes + hdr.preeditBytes > buf.size()) {
        return false;
    }

    out.valid = true;
    out.handled = (hdr.flags & kRespHandled) != 0;
    out.isComposing = (hdr.flags & kRespComposing) != 0;
    out.isLastPage = (hdr.flags & kRespLastPage) != 0;
    out.isReady = (hdr.flags & kRespReady) != 0;
    out.pageNo = hdr.pageNo;
    out.pageSize = hdr.pageSize;
    out.highlighted = hdr.highlighted;
    out.caretPos = hdr.caretPos;

    out.commit = Utf8BytesToWide(buf.data() + pos, hdr.commitBytes);
    pos += hdr.commitBytes;
    const size_t preeditOffset = pos;
    out.preedit = Utf8BytesToWide(buf.data() + preeditOffset, hdr.preeditBytes);
    pos += hdr.preeditBytes;

    // Convert Rime UTF-8 byte caret offset into UTF-16 code unit index for TSF3
    int32_t caretBytes = hdr.caretPos;
    if (caretBytes < 0) {
        caretBytes = 0;
    } else if (static_cast<uint32_t>(caretBytes) > hdr.preeditBytes) {
        caretBytes = static_cast<int32_t>(hdr.preeditBytes);
    }
    int32_t caretUtf16 = 0;
    if (caretBytes > 0) {
        int wlen = MultiByteToWideChar(
            CP_UTF8, 0,
            reinterpret_cast<const char*>(buf.data() + preeditOffset),
            caretBytes, nullptr, 0);
        if (wlen > 0) {
            caretUtf16 = wlen;
        }
    }
    if (caretUtf16 > static_cast<int32_t>(out.preedit.size())) {
        caretUtf16 = static_cast<int32_t>(out.preedit.size());
    }
    out.caretPos = caretUtf16;

    const size_t maxCands = (buf.size() - pos) / sizeof(BridgeCandHeader);
    if (hdr.candCount > maxCands) {
        return false;
    }

    out.candidates.clear();
    out.candidates.reserve(hdr.candCount);
    for (uint32_t i = 0; i < hdr.candCount; ++i) {
        if (pos + sizeof(BridgeCandHeader) > buf.size()) {
            return false;
        }
        BridgeCandHeader ch{};
        memcpy(&ch, buf.data() + pos, sizeof(ch));
        pos += sizeof(ch);
        if (pos + ch.textBytes + ch.commentBytes > buf.size()) {
            return false;
        }
        ParsedCandidate c;
        c.text = Utf8BytesToWide(buf.data() + pos, ch.textBytes);
        pos += ch.textBytes;
        c.comment = Utf8BytesToWide(buf.data() + pos, ch.commentBytes);
        pos += ch.commentBytes;
        out.candidates.push_back(std::move(c));
    }
    return true;
}

bool SendBridgeRequest(ReqOp op, uint32_t arg1, uint32_t arg2, uint32_t arg3, ParsedResponse& out) {
    out = ParsedResponse{};
    DWORD timeoutMs = g_settings.pipeTimeoutMs.load(std::memory_order_relaxed);

    AcquireSRWLockExclusive(&g_pipeLock);
    if (!EnsurePipeConnectedLocked()) {
        ReleaseSRWLockExclusive(&g_pipeLock);
        return false;
    }

    BridgeRequest req{kProtoMagic, kProtoVersion, static_cast<uint32_t>(op), arg1, arg2, arg3};
    bool ok = PipeWriteExactTimedLocked(&req, sizeof(req), timeoutMs);
    uint32_t respLen = 0;
    if (ok) {
        ok = PipeReadExactTimedLocked(&respLen, sizeof(respLen), timeoutMs);
    }
    std::vector<uint8_t> body;
    if (ok && respLen > 0 && respLen <= 262144) {
        body.resize(respLen);
        ok = PipeReadExactTimedLocked(body.data(), respLen, timeoutMs);
    } else if (ok) {
        ok = false;
    }

    if (!ok) {
        Wh_Log(L"[Pipe] Request op=%u failed/timed out, closing pipe (fail-open)", static_cast<uint32_t>(op));
        ClosePipeLocked(true);
        ReleaseSRWLockExclusive(&g_pipeLock);
        return false;
    }

    ReleaseSRWLockExclusive(&g_pipeLock);
    return ParseResponseBuffer(body, out);
}

// =============================================================================
// InputService.dll Function Pointers
// =============================================================================

using CandItem_Create_t = HRESULT(__cdecl*)(void** ppItem);
CandItem_Create_t CandItem_Create = nullptr;

using CandItem_SetDisplayString_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA const wchar_t* pszText);
CandItem_SetDisplayString_t CandItem_SetDisplayString = nullptr;

using CandList_Create_t = HRESULT(__cdecl*)(void** ppList);
CandList_Create_t CandList_Create = nullptr;

using CandList_AddItem_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pItem);
CandList_AddItem_t CandList_AddItem = nullptr;

using CandList_SetCountPerPage_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA unsigned int countPerPage);
CandList_SetCountPerPage_t CandList_SetCountPerPage = nullptr;

using EditBuf_StartComposition_t = HRESULT(IME_THISCALL*)(THIS_DECL);
EditBuf_StartComposition_t EditBuf_StartComposition_Original = nullptr;

using EditBuf_CompleteComposition_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA int options);
EditBuf_CompleteComposition_t EditBuf_CompleteComposition_Original = nullptr;

using EditBuf_UpdateText_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA const void* pPreedit, const void* pComposing);
EditBuf_UpdateText_t EditBuf_UpdateText_Original = nullptr;

using CandClient_Initialize_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pWinClient);
CandClient_Initialize_t CandClient_Initialize_Original = nullptr;

using CandClient_Uninitialize_t = HRESULT(IME_THISCALL*)(THIS_DECL);
CandClient_Uninitialize_t CandClient_Uninitialize_Original = nullptr;

using CandClient_SubmitCandidateList_t =
    HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pCandList, unsigned int listType, void* pHandler);
CandClient_SubmitCandidateList_t CandClient_SubmitCandidateList_Original = nullptr;

using CandClient_Hide_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA unsigned int listType);
CandClient_Hide_t CandClient_Hide_Original = nullptr;

using CandClient_HideAll_t = HRESULT(IME_THISCALL*)(THIS_DECL);
CandClient_HideAll_t CandClient_HideAll_Original = nullptr;

using Host_OnKeyDown_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs);
Host_OnKeyDown_t Host_OnKeyDown_Original = nullptr;

using Host_OnKeyUp_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs);
Host_OnKeyUp_t Host_OnKeyUp_Original = nullptr;

using Host_OnFocusRemoved_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pContext, void* pArgs);
Host_OnFocusRemoved_t Host_OnFocusRemoved_Original = nullptr;

using EditBuf_SetEditBuffer_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pEditBuf);
EditBuf_SetEditBuffer_t EditBuf_SetEditBuffer_Original = nullptr;

using EditBuf_RefreshComposition_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA void* pPool);
EditBuf_RefreshComposition_t EditBuf_RefreshComposition_Original = nullptr;

using ImeSettingHelper_GetCWCandidateCountSetting_t = HRESULT(__cdecl*)(unsigned long* pCount);
ImeSettingHelper_GetCWCandidateCountSetting_t ImeSettingHelper_GetCWCandidateCountSetting = nullptr;

using ImeSettingHelper_GetCWCandidateSwitchKeySetting_t = HRESULT(__cdecl*)(unsigned long* pSetting);
ImeSettingHelper_GetCWCandidateSwitchKeySetting_t ImeSettingHelper_GetCWCandidateSwitchKeySetting = nullptr;

using ImeSettingHelper_GetImeSettingUlong_t = HRESULT(__cdecl*)(unsigned int settingId, unsigned long* pValue);
ImeSettingHelper_GetImeSettingUlong_t ImeSettingHelper_GetImeSettingUlong = nullptr;

constexpr unsigned int kChxImeSettingId_CharInputByPhraseKey = 0x15;

using ImeSettingHelper_GetImeOutputCharset_t = HRESULT(__cdecl*)(unsigned long* pCharset);
ImeSettingHelper_GetImeOutputCharset_t ImeSettingHelper_GetImeOutputCharset = nullptr;

using ImeSettingHelper_SetImeOutputCharset_t = HRESULT(__cdecl*)(unsigned long charset);
ImeSettingHelper_SetImeOutputCharset_t ImeSettingHelper_SetImeOutputCharset_Original = nullptr;

using ImeConfigMgr_OnUpdate_t = HRESULT(IME_THISCALL*)(THIS_DECL);
ImeConfigMgr_OnUpdate_t ImeConfigMgr_OnUpdate_Original = nullptr;

using ProcCtx_RefreshImeSettings_t = HRESULT(IME_THISCALL*)(THIS_DECL);
ProcCtx_RefreshImeSettings_t ProcCtx_RefreshImeSettings_Original = nullptr;

using ProcCtx_SetConversionMode_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA unsigned long mode);
ProcCtx_SetConversionMode_t ProcCtx_SetConversionMode_Original = nullptr;

using ProcCtx_ToggleInputMode_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA unsigned long modeFlag);
ProcCtx_ToggleInputMode_t ProcCtx_ToggleInputMode_Original = nullptr;

using ProcCtx_SetFocus_t = HRESULT(IME_THISCALL*)(THIS_DECL_COMMA bool hasFocus, void* pEditBufClient);
ProcCtx_SetFocus_t ProcCtx_SetFocus_Original = nullptr;

using ProcCtx_BoolQuery_t = HRESULT(IME_THISCALL*)(THIS_DECL);
ProcCtx_BoolQuery_t ProcCtx_IsChinesePunctuation = nullptr;
ProcCtx_BoolQuery_t ProcCtx_IsFullShape = nullptr;
ProcCtx_BoolQuery_t ProcCtx_IsEnglishMode = nullptr;
ProcCtx_BoolQuery_t ProcCtx_IsPasswordInput = nullptr;
ProcCtx_BoolQuery_t ProcCtx_IsSecureMode = nullptr;

HRESULT CallProcCtxBoolQuery(void* pProcCtx, ProcCtx_BoolQuery_t fn, size_t vtblSlot) {
    if (!pProcCtx) {
        return E_FAIL;
    }
    if (fn) {
        return fn(
#ifdef _WIN64
            pProcCtx
#else
            pProcCtx, nullptr
#endif
        );
    }
    void** vtbl = *reinterpret_cast<void***>(pProcCtx);
    if (vtbl && vtbl[vtblSlot]) {
        using VtblQuery_t = HRESULT(WINAPI*)(void*);
        return reinterpret_cast<VtblQuery_t>(vtbl[vtblSlot])(pProcCtx);
    }
    return E_FAIL;
}

void UpdateNativeEnglishMode(bool isEnglish, const wchar_t* source) {
    bool prev = g_asciiMode.exchange(isEnglish, std::memory_order_acq_rel);
    if (prev != isEnglish) {
        Wh_Log(L"[Sync] %s -> englishMode=%d (prev=%d)", source, isEnglish ? 1 : 0, prev ? 1 : 0);
    }
}

void RefreshNativeEnglishMode(void* pProcCtx, const wchar_t* source) {
    // IProcessorContext::IsEnglishMode is vtbl[15] (+0x78) on ChxIME::ProcessorContext
    HRESULT hr = CallProcCtxBoolQuery(pProcCtx, ProcCtx_IsEnglishMode, 15);
    if (hr == S_OK || hr == S_FALSE) {
        UpdateNativeEnglishMode(hr == S_OK, source);
    }
}

bool IsNativeEnglishMode(void* pProcCtx) {
    if (pProcCtx) {
        HRESULT hr = CallProcCtxBoolQuery(pProcCtx, ProcCtx_IsEnglishMode, 15);
        if (hr == S_OK || hr == S_FALSE) {
            bool isEng = (hr == S_OK);
            UpdateNativeEnglishMode(isEng, L"IsEnglishMode");
            return isEng;
        }
    }
    return g_asciiMode.load(std::memory_order_acquire);
}

bool IsNativePasswordOrSecureInput(void* pProcCtx) {
    if (!pProcCtx) {
        return false;
    }
    // IProcessorContext::IsPasswordInput = vtbl[12] (+0x60), IsSecureMode = vtbl[21] (+0xa8)
    if (CallProcCtxBoolQuery(pProcCtx, ProcCtx_IsPasswordInput, 12) == S_OK) {
        return true;
    }
    if (CallProcCtxBoolQuery(pProcCtx, ProcCtx_IsSecureMode, 21) == S_OK) {
        return true;
    }
    return false;
}

void UpdateDesiredAsciiPunct(int32_t asciiPunct, const wchar_t* source) {
    int32_t prev = g_desiredAsciiPunct.exchange(asciiPunct, std::memory_order_acq_rel);
    if (prev != asciiPunct) {
        Wh_Log(L"[Sync] %s -> ascii_punct=%d (prev=%d)", source, asciiPunct, prev);
    }
}

void RefreshNativePunctuation(void* pProcCtx) {
    // IProcessorContext::IsChinesePunctuation is vtbl[17] (+0x88) on ChxIME::ProcessorContext
    HRESULT hr = CallProcCtxBoolQuery(pProcCtx, ProcCtx_IsChinesePunctuation, 17);
    if (hr == S_OK || hr == S_FALSE) {
        UpdateDesiredAsciiPunct((hr == S_OK) ? 0 : 1, L"IsChinesePunctuation");
    }
}

void UpdateDesiredFullShape(int32_t fullShape, const wchar_t* source) {
    int32_t prev = g_desiredFullShape.exchange(fullShape, std::memory_order_acq_rel);
    if (prev != fullShape) {
        Wh_Log(L"[Sync] %s -> full_shape=%d (prev=%d)", source, fullShape, prev);
    }
}

void RefreshNativeFullShape(void* pProcCtx) {
    // IProcessorContext::IsFullShape is vtbl[16] (+0x80) on ChxIME::ProcessorContext (S_OK = full shape)
    HRESULT hr = CallProcCtxBoolQuery(pProcCtx, ProcCtx_IsFullShape, 16);
    if (hr == S_OK || hr == S_FALSE) {
        UpdateDesiredFullShape((hr == S_OK) ? 1 : 0, L"IsFullShape");
    }
}

void RefreshNativeCandidateCount() {
    if (!ImeSettingHelper_GetCWCandidateCountSetting) {
        return;
    }
    unsigned long count = 0;
    HRESULT hr = ImeSettingHelper_GetCWCandidateCountSetting(&count);
    if (SUCCEEDED(hr) && count >= 1 && count <= 10) {
        uint32_t prev = g_desiredPageSize.exchange(static_cast<uint32_t>(count), std::memory_order_acq_rel);
        if (prev != count) {
            Wh_Log(L"[Sync] Native candidate count=%lu (prev=%u)", count, prev);
        }
    }
}

void RefreshNativePagingAndPhraseKeys() {
    if (ImeSettingHelper_GetCWCandidateSwitchKeySetting) {
        unsigned long raw = 0;
        if (SUCCEEDED(ImeSettingHelper_GetCWCandidateSwitchKeySetting(&raw))) {
            uint32_t mask = 0;
            if ((raw & 0x0F00u) == 0) mask |= kPagingMinusEqual;
            if ((raw & 0x00F0u) == 0) mask |= kPagingCommaPeriod;
            if ((raw & 0x000Fu) == 0) mask |= kPagingSquareBrackets;
            uint32_t prev = g_nativePagingKeys.exchange(mask, std::memory_order_acq_rel);
            if (prev != mask) {
                Wh_Log(L"[Sync] Native paging keys raw=0x%04lX -> mask=0x%X (-/==%d ,/.=%d [/]=%d)",
                       raw, mask,
                       (mask & kPagingMinusEqual) ? 1 : 0,
                       (mask & kPagingCommaPeriod) ? 1 : 0,
                       (mask & kPagingSquareBrackets) ? 1 : 0);
            }
        }
    }

    if (ImeSettingHelper_GetImeSettingUlong) {
        unsigned long mode = 0;
        if (SUCCEEDED(ImeSettingHelper_GetImeSettingUlong(kChxImeSettingId_CharInputByPhraseKey, &mode))) {
            uint32_t clamped = (mode <= 2) ? static_cast<uint32_t>(mode) : 0u;
            uint32_t prev = g_nativePhraseCharMode.exchange(clamped, std::memory_order_acq_rel);
            if (prev != clamped) {
                Wh_Log(L"[Sync] Native CharInputByPhrase mode=%u (prev=%u; 0=off 1=-/= 2=[/])",
                       clamped, prev);
            }
        }
    }
}

bool TryResolveNativeComposingAction(uint32_t keysym, ReqOp& outOp, uint32_t& outArg1) {
    uint32_t paging = g_nativePagingKeys.load(std::memory_order_acquire);
    // Paging keys take priority over CharInputByPhrase even if registry settings overlap
    if ((paging & kPagingMinusEqual) && (keysym == '-' || keysym == '=')) {
        outOp = ReqOp::ChangePage;
        outArg1 = (keysym == '-') ? 1u : 0u;  // 1=backward (prev), 0=forward (next)
        return true;
    }
    if ((paging & kPagingCommaPeriod) && (keysym == ',' || keysym == '.')) {
        outOp = ReqOp::ChangePage;
        outArg1 = (keysym == ',') ? 1u : 0u;
        return true;
    }
    if ((paging & kPagingSquareBrackets) && (keysym == '[' || keysym == ']')) {
        outOp = ReqOp::ChangePage;
        outArg1 = (keysym == '[') ? 1u : 0u;
        return true;
    }

    uint32_t phraseMode = g_nativePhraseCharMode.load(std::memory_order_acquire);
    if (phraseMode == 1 && (keysym == '-' || keysym == '=')) {
        outOp = ReqOp::SelectChar;
        outArg1 = (keysym == '=') ? 1u : 0u;  // 0=first char, 1=last char
        return true;
    }
    if (phraseMode == 2 && (keysym == '[' || keysym == ']')) {
        outOp = ReqOp::SelectChar;
        outArg1 = (keysym == ']') ? 1u : 0u;  // 0=first char, 1=last char
        return true;
    }
    return false;
}

void RefreshNativeOutputCharset() {
    if (!ImeSettingHelper_GetImeOutputCharset) {
        return;
    }
    unsigned long charset = 0;
    HRESULT hr = ImeSettingHelper_GetImeOutputCharset(&charset);
    if (SUCCEEDED(hr)) {
        int32_t trad = (charset != 0) ? 1 : 0;
        int32_t prev = g_desiredTraditional.exchange(trad, std::memory_order_acq_rel);
        if (prev != trad) {
            Wh_Log(L"[Sync] Native output charset=%lu -> traditional=%d (prev=%d)", charset, trad, prev);
        }
    }
}

void SyncPageSizeIfNeeded() {
    uint32_t desired = g_desiredPageSize.load(std::memory_order_acquire);
    if (desired == 0) {
        RefreshNativeCandidateCount();
        desired = g_desiredPageSize.load(std::memory_order_acquire);
    }
    if (desired == 0 || desired == g_syncedPageSize.load(std::memory_order_acquire)) {
        return;
    }
    ParsedResponse syncResp;
    if (SendBridgeRequest(ReqOp::SetPageSize, desired, 0, 0, syncResp) &&
        syncResp.valid && syncResp.isReady && syncResp.handled) {
        g_syncedPageSize.store(desired, std::memory_order_release);
        Wh_Log(L"[Sync] Synced Rime page_size=%u", desired);
    }
}

void SyncOptionsIfNeeded() {
    int32_t desiredTrad = g_desiredTraditional.load(std::memory_order_acquire);
    if (desiredTrad < 0) {
        RefreshNativeOutputCharset();
        desiredTrad = g_desiredTraditional.load(std::memory_order_acquire);
    }
    if (void* pProcCtx = g_activeProcessorContext.load(std::memory_order_acquire)) {
        RefreshNativePunctuation(pProcCtx);
        RefreshNativeFullShape(pProcCtx);
    }
    int32_t desiredPunct = g_desiredAsciiPunct.load(std::memory_order_acquire);
    int32_t desiredFullShape = g_desiredFullShape.load(std::memory_order_acquire);

    uint32_t validMask = 0;
    uint32_t valueMask = 0;
    if (desiredTrad >= 0 && desiredTrad != g_syncedTraditional.load(std::memory_order_acquire)) {
        validMask |= kOptTraditional;
        if (desiredTrad != 0) {
            valueMask |= kOptTraditional;
        }
    }
    if (desiredPunct >= 0 && desiredPunct != g_syncedAsciiPunct.load(std::memory_order_acquire)) {
        validMask |= kOptAsciiPunct;
        if (desiredPunct != 0) {
            valueMask |= kOptAsciiPunct;
        }
    }
    if (desiredFullShape >= 0 && desiredFullShape != g_syncedFullShape.load(std::memory_order_acquire)) {
        validMask |= kOptFullShape;
        if (desiredFullShape != 0) {
            valueMask |= kOptFullShape;
        }
    }
    if (validMask == 0) {
        return;
    }

    ParsedResponse syncResp;
    if (SendBridgeRequest(ReqOp::SyncOptions, validMask, valueMask, 0, syncResp) &&
        syncResp.valid && syncResp.isReady && syncResp.handled) {
        if (validMask & kOptTraditional) {
            g_syncedTraditional.store(desiredTrad, std::memory_order_release);
        }
        if (validMask & kOptAsciiPunct) {
            g_syncedAsciiPunct.store(desiredPunct, std::memory_order_release);
        }
        if (validMask & kOptFullShape) {
            g_syncedFullShape.store(desiredFullShape, std::memory_order_release);
        }
        Wh_Log(L"[Sync] Synced Rime options valid=0x%X value=0x%X (trad=%d ascii_punct=%d full_shape=%d)",
               validMask, valueMask, desiredTrad, desiredPunct, desiredFullShape);
    }
}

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

// =============================================================================
// TSF3 EditBuffer & Native CandidateClient Drivers
// =============================================================================

void CommitTextViaEditBuffer(void* pEditBuf, const wchar_t* text) {
    if (!pEditBuf ||
        !EditBuf_StartComposition_Original ||
        !EditBuf_UpdateText_Original ||
        !EditBuf_CompleteComposition_Original) {
        return;
    }
#ifdef _WIN64
    const auto* base = reinterpret_cast<const uint8_t*>(pEditBuf);
    void* pCoreEditBuf = *reinterpret_cast<void* const*>(base + 0x10);
    if (!pCoreEditBuf) {
        return;
    }
    void* pCoreComp = *reinterpret_cast<void* const*>(base + 0x18);
    HRESULT hrStart = pCoreComp ? S_OK : EditBuf_StartComposition_Original(pEditBuf);
    if (SUCCEEDED(hrStart)) {
        MsvcWStringView sText = MakeMsvcWStringView(text);
        MsvcWStringView sEmpty = MakeMsvcWStringView(L"");
        EditBuf_UpdateText_Original(pEditBuf, &sText, &sEmpty);
        EditBuf_CompleteComposition_Original(pEditBuf, 0);
        g_lastPreedit.clear();
    }
#endif
}

void UpdatePreeditViaEditBuffer(void* pEditBuf, const wchar_t* preedit, int32_t caretPosUtf16) {
    if (!pEditBuf ||
        !EditBuf_StartComposition_Original ||
        !EditBuf_UpdateText_Original) {
        return;
    }
#ifdef _WIN64
    const auto* base = reinterpret_cast<const uint8_t*>(pEditBuf);
    void* pCoreEditBuf = *reinterpret_cast<void* const*>(base + 0x10);
    if (!pCoreEditBuf) {
        return;
    }
    void* pCoreComp = *reinterpret_cast<void* const*>(base + 0x18);
    bool textChanged = (!pCoreComp || g_lastPreedit != preedit);
    HRESULT hrStart = pCoreComp ? S_OK : EditBuf_StartComposition_Original(pEditBuf);
    if (SUCCEEDED(hrStart)) {
        if (textChanged) {
            MsvcWStringView sEmpty = MakeMsvcWStringView(L"");
            MsvcWStringView sPreedit = MakeMsvcWStringView(preedit);
            EditBuf_UpdateText_Original(pEditBuf, &sEmpty, &sPreedit);
            g_lastPreedit = preedit ? preedit : L"";
        }

        // Sync caret inside TSF3 composition via ICoreTextComposition vtbl[14] (+0x70),
        // matching ChxIME::EditBufferClientTSF3::_RefreshCaretInComposition.
        pCoreComp = *reinterpret_cast<void* const*>(base + 0x18);
        if (pCoreComp) {
            int32_t preeditLen = preedit ? static_cast<int32_t>(wcslen(preedit)) : 0;
            int32_t clamped = caretPosUtf16;
            if (clamped < 0) {
                clamped = 0;
            } else if (clamped > preeditLen) {
                clamped = preeditLen;
            }
            void** compVtbl = *reinterpret_cast<void***>(pCoreComp);
            if (compVtbl && compVtbl[14]) {
                using Comp_SetCaret_t = HRESULT(WINAPI*)(void*, uint64_t);
                uint64_t packedCaret = static_cast<uint64_t>(static_cast<uint32_t>(clamped));
                HRESULT hrCaret = reinterpret_cast<Comp_SetCaret_t>(compVtbl[14])(pCoreComp, packedCaret);
                if (g_settings.logVerbose.load(std::memory_order_relaxed)) {
                    Wh_Log(L"[Caret] preedit='%s' len=%d caret=%d changed=%d hr=0x%08lX",
                           preedit ? preedit : L"", preeditLen, clamped,
                           textChanged ? 1 : 0, static_cast<unsigned long>(hrCaret));
                }
            }
        }
    }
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
    EditBuf_CompleteComposition_Original(pEditBuf, 2);
    g_lastPreedit.clear();
#endif
}

void ShowRimeCandidates(const ParsedResponse& resp);
void HideRimeCandidates();
void ApplyRimeResponse(const ParsedResponse& resp);

// Minimal static ICandidateUIHandler2 COM stub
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
HRESULT STDMETHODCALLTYPE DummyHandler_Stub(void*, uintptr_t, uintptr_t, uintptr_t) {
    return S_OK;
}
#else
HRESULT STDMETHODCALLTYPE DummyHandler_Stub(void*) {
    return S_OK;
}
#endif

HRESULT STDMETHODCALLTYPE DummyHandler_OnCandidateItemSelected(
    void* /*pThis*/,
    unsigned int index,
    void* /*pList*/,
    uint32_t /*selectType*/) {
    if (!g_settings.enabled.load(std::memory_order_relaxed)) {
        return S_OK;
    }

    ParsedResponse resp;
    if (SendBridgeRequest(ReqOp::Select, index, 0, 0, resp) && resp.valid) {
        ApplyRimeResponse(resp);
    } else {
        g_isComposing.store(false, std::memory_order_release);
        HideRimeCandidates();
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DummyHandler_OnCandidateItemHighlighted(
    void* /*pThis*/,
    unsigned int index,
    void* /*pList*/) {
    if (!g_settings.enabled.load(std::memory_order_relaxed) ||
        !g_isComposing.load(std::memory_order_acquire) ||
        g_isSubmittingCandList.load(std::memory_order_acquire)) {
        return S_OK;
    }

    int32_t idx = static_cast<int32_t>(index);
    int32_t prev = g_lastHighlightedIndex.exchange(idx, std::memory_order_acq_rel);
    if (prev == idx) {
        return S_OK;
    }

    ParsedResponse hiResp;
    SendBridgeRequest(ReqOp::Highlight, index, 0, 0, hiResp);

    uint32_t total = g_lastSubmittedCandCount.load(std::memory_order_acquire);
    uint32_t pageSize = g_lastSubmittedPageSize.load(std::memory_order_acquire);
    if (!g_lastCandListExhausted.load(std::memory_order_acquire) &&
        total > 0 && index + pageSize >= total) {
        ParsedResponse moreResp;
        if (SendBridgeRequest(ReqOp::LoadMore, index + 50, 0, 0, moreResp) &&
            moreResp.valid && !moreResp.candidates.empty()) {
            ShowRimeCandidates(moreResp);
        }
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DummyHandler_OnRequestCandidateItems(void* /*pThis*/) {
    if (!g_settings.enabled.load(std::memory_order_relaxed) ||
        !g_isComposing.load(std::memory_order_acquire) ||
        g_isSubmittingCandList.load(std::memory_order_acquire) ||
        g_lastCandListExhausted.load(std::memory_order_acquire)) {
        return S_OK;
    }

    ParsedResponse moreResp;
    if (SendBridgeRequest(ReqOp::LoadMore, 0, 0, 0, moreResp) &&
        moreResp.valid && !moreResp.candidates.empty()) {
        ShowRimeCandidates(moreResp);
    }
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
    reinterpret_cast<void*>(&DummyHandler_OnCandidateItemHighlighted),
    reinterpret_cast<void*>(&DummyHandler_Stub<9>),
    reinterpret_cast<void*>(&DummyHandler_Stub<10>),
    reinterpret_cast<void*>(&DummyHandler_OnRequestCandidateItems),
    reinterpret_cast<void*>(&DummyHandler_Stub<12>),
    reinterpret_cast<void*>(&DummyHandler_Stub<13>),
    reinterpret_cast<void*>(&DummyHandler_Stub<14>),
    reinterpret_cast<void*>(&DummyHandler_Stub<15>),
};

DummyCandidateUIHandler2 g_dummyCandHandler = {g_dummyCandHandlerVtbl};

void ShowRimeCandidates(const ParsedResponse& resp) {
    void* pCandClient = g_activeCandidateClient.load(std::memory_order_acquire);
    if (!pCandClient ||
        !CandClient_SubmitCandidateList_Original ||
        !CandList_Create ||
        !CandItem_Create ||
        !CandItem_SetDisplayString ||
        !CandList_AddItem) {
        return;
    }

    void* pList = nullptr;
    if (FAILED(CandList_Create(&pList)) || !pList) {
        return;
    }

    unsigned int perPage = (resp.pageSize > 0) ? static_cast<unsigned int>(resp.pageSize)
                                               : static_cast<unsigned int>(resp.candidates.size());
    if (CandList_SetCountPerPage && perPage > 0) {
        CandList_SetCountPerPage(
#ifdef _WIN64
            pList,
#else
            pList, nullptr,
#endif
            perPage);
    }

    bool showComments = g_settings.showComments.load(std::memory_order_relaxed);
    for (size_t i = 0; i < resp.candidates.size(); ++i) {
        void* pItem = nullptr;
        if (SUCCEEDED(CandItem_Create(&pItem)) && pItem) {
            std::wstring label = resp.candidates[i].text;
            if (showComments && !resp.candidates[i].comment.empty()) {
                label += L" ";
                label += resp.candidates[i].comment;
            }
            if (SUCCEEDED(CandItem_SetDisplayString(
#ifdef _WIN64
                    pItem,
#else
                    pItem, nullptr,
#endif
                    label.c_str()))) {
                CandList_AddItem(
#ifdef _WIN64
                    pList,
#else
                    pList, nullptr,
#endif
                    pItem);
            }
            ComRelease(pItem);
        }
    }

    unsigned int highlightIdx = 0;
    if (resp.highlighted > 0 && static_cast<size_t>(resp.highlighted) < resp.candidates.size()) {
        highlightIdx = static_cast<unsigned int>(resp.highlighted);
    }

    g_lastSubmittedCandCount.store(static_cast<uint32_t>(resp.candidates.size()), std::memory_order_release);
    g_lastSubmittedPageSize.store(perPage > 0 ? perPage : 5, std::memory_order_release);
    g_lastHighlightedIndex.store(static_cast<int32_t>(highlightIdx), std::memory_order_release);
    g_lastCandListExhausted.store(resp.isLastPage, std::memory_order_release);

    if (!g_settings.enabled.load(std::memory_order_acquire)) {
        ComRelease(pList);
        return;
    }

    g_isSubmittingCandList.store(true, std::memory_order_release);
    CandClient_SubmitCandidateList_Original(
#ifdef _WIN64
        pCandClient,
#else
        pCandClient, nullptr,
#endif
        pList,
        highlightIdx,
        &g_dummyCandHandler);
    g_isSubmittingCandList.store(false, std::memory_order_release);

    ComRelease(pList);
}

void HideRimeCandidates() {
    g_lastSubmittedCandCount.store(0, std::memory_order_release);
    g_lastHighlightedIndex.store(-1, std::memory_order_release);
    g_lastCandListExhausted.store(true, std::memory_order_release);

    void* pCandClient = g_activeCandidateClient.load(std::memory_order_acquire);
    if (!pCandClient || !CandClient_Hide_Original) {
        return;
    }
    CandClient_Hide_Original(
#ifdef _WIN64
        pCandClient,
#else
        pCandClient, nullptr,
#endif
        0);
}

void ApplyRimeResponse(const ParsedResponse& resp) {
    void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);

    if (!resp.commit.empty()) {
        CommitTextViaEditBuffer(pEditBuf, resp.commit.c_str());
    }

    if (!resp.preedit.empty()) {
        UpdatePreeditViaEditBuffer(pEditBuf, resp.preedit.c_str(), resp.caretPos);
    } else if (resp.commit.empty() && !resp.isComposing) {
        CancelCompositionViaEditBuffer(pEditBuf);
    }

    if (!resp.candidates.empty()) {
        ShowRimeCandidates(resp);
    } else {
        HideRimeCandidates();
    }

    g_isComposing.store(resp.isComposing, std::memory_order_release);
}

// =============================================================================
// Windows VK -> X11 Keysym + Rime Modifier Mask Mapping
// =============================================================================

constexpr uint32_t kRimeShiftMask = 1u << 0;
constexpr uint32_t kRimeLockMask = 1u << 1;
constexpr uint32_t kRimeControlMask = 1u << 2;
constexpr uint32_t kRimeAltMask = 1u << 3;

bool IsModifierVk(uint32_t vk) {
    switch (vk) {
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
        case VK_LWIN:
        case VK_RWIN:
        case VK_CAPITAL:
            return true;
        default:
            return false;
    }
}

uint32_t MapVkToKeysym(const CoreKeyInfo& key, bool shiftDown) {
    switch (key.virtualKey) {
        case VK_BACK:     return 0xff08;
        case VK_TAB:      return 0xff09;
        case VK_RETURN:   return 0xff0d;
        case VK_ESCAPE:   return 0xff1b;
        case VK_SPACE:    return 0x0020;
        case VK_PRIOR:    return 0xff55;
        case VK_NEXT:     return 0xff56;
        case VK_END:      return 0xff57;
        case VK_HOME:     return 0xff50;
        case VK_LEFT:     return 0xff51;
        case VK_UP:       return 0xff52;
        case VK_RIGHT:    return 0xff53;
        case VK_DOWN:     return 0xff54;
        case VK_DELETE:   return 0xffff;
        case VK_NUMPAD0:  return 0xffb0;
        case VK_NUMPAD1:  return 0xffb1;
        case VK_NUMPAD2:  return 0xffb2;
        case VK_NUMPAD3:  return 0xffb3;
        case VK_NUMPAD4:  return 0xffb4;
        case VK_NUMPAD5:  return 0xffb5;
        case VK_NUMPAD6:  return 0xffb6;
        case VK_NUMPAD7:  return 0xffb7;
        case VK_NUMPAD8:  return 0xffb8;
        case VK_NUMPAD9:  return 0xffb9;
        case VK_MULTIPLY: return 0xffaa;
        case VK_ADD:      return 0xffab;
        case VK_SUBTRACT: return 0xffad;
        case VK_DECIMAL:  return 0xffae;
        case VK_DIVIDE:   return 0xffaf;
        default:
            break;
    }

    if (key.virtualKey >= VK_F1 && key.virtualKey <= VK_F12) {
        return 0xffbe + (key.virtualKey - VK_F1);
    }

    // Prefer WinRT UnicodeString for printable ASCII (handles Shift symbols cleanly)
    if (key.unicode.size() == 1) {
        wchar_t ch = key.unicode[0];
        if (ch >= 0x20 && ch <= 0x7E) {
            return static_cast<uint32_t>(ch);
        }
    }

    // Fallback when Ctrl/Alt suppressed UnicodeString
    if (key.virtualKey >= 'A' && key.virtualKey <= 'Z') {
        return shiftDown ? key.virtualKey : (key.virtualKey - 'A' + 'a');
    }
    if (key.virtualKey >= '0' && key.virtualKey <= '9') {
        return key.virtualKey;
    }
    switch (key.virtualKey) {
        case VK_OEM_MINUS:  return shiftDown ? '_' : '-';
        case VK_OEM_PLUS:   return shiftDown ? '+' : '=';
        case VK_OEM_4:      return shiftDown ? '{' : '[';
        case VK_OEM_6:      return shiftDown ? '}' : ']';
        case VK_OEM_1:      return shiftDown ? ':' : ';';
        case VK_OEM_7:      return shiftDown ? '"' : '\'';
        case VK_OEM_COMMA:  return shiftDown ? '<' : ',';
        case VK_OEM_PERIOD: return shiftDown ? '>' : '.';
        case VK_OEM_2:      return shiftDown ? '?' : '/';
        case VK_OEM_5:      return shiftDown ? '|' : '\\';
        case VK_OEM_3:      return shiftDown ? '~' : '`';
        default:
            return 0;
    }
}

// =============================================================================
// Hooks
// =============================================================================

bool CanDeliverRimeOutput() {
#ifdef _WIN64
    return g_activeEditBufferClient.load(std::memory_order_acquire) != nullptr &&
           g_activeCandidateClient.load(std::memory_order_acquire) != nullptr &&
           EditBuf_StartComposition_Original != nullptr &&
           EditBuf_UpdateText_Original != nullptr &&
           EditBuf_CompleteComposition_Original != nullptr &&
           CandClient_SubmitCandidateList_Original != nullptr &&
           CandClient_Hide_Original != nullptr &&
           CandList_Create != nullptr &&
           CandItem_Create != nullptr &&
           CandItem_SetDisplayString != nullptr &&
           CandList_AddItem != nullptr;
#else
    return false;
#endif
}

HRESULT IME_THISCALL Host_OnKeyDown_Hook(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs) {
    if (!g_settings.enabled.load(std::memory_order_relaxed)) {
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    CoreKeyInfo key = ReadCoreTextKeyEventArgs(pKeyEventArgs);
    if (!key.valid) {
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    if (IsModifierVk(key.virtualKey)) {
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    bool winDown = IsContextKeyDown(pContext, VK_LWIN) || IsContextKeyDown(pContext, VK_RWIN);
    bool ctrlDown = IsContextKeyDown(pContext, VK_CONTROL);
    bool altDown = IsContextKeyDown(pContext, VK_MENU);
    bool shiftDown = IsContextKeyDown(pContext, VK_SHIFT);
    bool capsOn = IsContextKeyLocked(pContext, VK_CAPITAL);
    bool composing = g_isComposing.load(std::memory_order_acquire);
    void* pProcCtx = g_activeProcessorContext.load(std::memory_order_acquire);

    // Always bypass password/PIN/secure input fields so sensitive input never enters Rime
    if (IsNativePasswordOrSecureInput(pProcCtx)) {
        if (composing) {
            void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);
            CancelCompositionViaEditBuffer(pEditBuf);
            ParsedResponse clearResp;
            SendBridgeRequest(ReqOp::Clear, 0, 0, 0, clearResp);
            HideRimeCandidates();
            g_isComposing.store(false, std::memory_order_release);
        }
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    bool englishMode = IsNativeEnglishMode(pProcCtx);
    bool isShiftSpace = (key.virtualKey == VK_SPACE) && shiftDown && !ctrlDown && !altDown;

    // Always bypass Win shortcuts; bypass Ctrl/Alt/CapsLock/English mode/Shift+Space when not composing
    if (winDown || (!composing && (ctrlDown || altDown || capsOn || englishMode || isShiftSpace))) {
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    uint32_t keysym = MapVkToKeysym(key, shiftDown);
    if (keysym == 0) {
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    ReqOp directOp = ReqOp::Key;
    uint32_t directArg1 = 0;
    bool useDirectAction = false;
    if (composing && !ctrlDown && !altDown && !shiftDown &&
        g_lastSubmittedCandCount.load(std::memory_order_acquire) > 0) {
        useDirectAction = TryResolveNativeComposingAction(keysym, directOp, directArg1);
    }

    if (!composing && !CanDeliverRimeOutput()) {
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    uint32_t mask = 0;
    if (shiftDown) mask |= kRimeShiftMask;
    if (capsOn)    mask |= kRimeLockMask;
    if (ctrlDown)  mask |= kRimeControlMask;
    if (altDown)   mask |= kRimeAltMask;

    if (!composing) {
        SyncPageSizeIfNeeded();
    }
    SyncOptionsIfNeeded();

    ParsedResponse resp;
    bool rpcOk = useDirectAction
                     ? SendBridgeRequest(directOp, directArg1, 0, key.virtualKey, resp)
                     : SendBridgeRequest(ReqOp::Key, keysym, mask, key.virtualKey, resp);
    if (!rpcOk || !resp.valid || !resp.isReady) {
        // Fail-open to native Microsoft Pinyin
        if (composing) {
            void* pEditBuf = g_activeEditBufferClient.load(std::memory_order_acquire);
            CancelCompositionViaEditBuffer(pEditBuf);
            HideRimeCandidates();
            g_isComposing.store(false, std::memory_order_release);
        }
        return Host_OnKeyDown_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    if (!resp.handled) {
        // Rime explicitly declined the key (e.g., navigation/Enter/Escape when idle).
        // Pass straight to target app without letting MS Pinyin hijack it.
        SetCoreTextKeyEventHandled(pKeyEventArgs, false);
        return S_OK;
    }

    if (key.virtualKey < 256) {
        AcquireSRWLockExclusive(&g_stateLock);
        g_swallowedVks[key.virtualKey] = true;
        ReleaseSRWLockExclusive(&g_stateLock);
    }

    SetCoreTextKeyEventHandled(pKeyEventArgs, true);
    ApplyRimeResponse(resp);

    if (g_settings.logVerbose.load(std::memory_order_relaxed)) {
        Wh_Log(L"[Rime][KeyDown] VK=0x%02X sym=0x%X commit='%s' preedit='%s' cands=%zu",
               key.virtualKey, keysym, resp.commit.c_str(), resp.preedit.c_str(),
               resp.candidates.size());
    }
    return S_OK;
}

HRESULT IME_THISCALL Host_OnKeyUp_Hook(THIS_DECL_COMMA void* pContext, void* pKeyEventArgs) {
    if (!g_settings.enabled.load(std::memory_order_relaxed)) {
        return Host_OnKeyUp_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
    }

    CoreKeyInfo key = ReadCoreTextKeyEventArgs(pKeyEventArgs);
    bool swallowed = false;
    if (key.valid && key.virtualKey < 256) {
        AcquireSRWLockExclusive(&g_stateLock);
        swallowed = g_swallowedVks[key.virtualKey];
        g_swallowedVks[key.virtualKey] = false;
        ReleaseSRWLockExclusive(&g_stateLock);
    }

    if (swallowed) {
        SetCoreTextKeyEventHandled(pKeyEventArgs, true);
        return S_OK;
    }

    return Host_OnKeyUp_Original(THIS_PASS_COMMA pContext, pKeyEventArgs);
}

HRESULT IME_THISCALL Host_OnFocusRemoved_Hook(THIS_DECL_COMMA void* pContext, void* pArgs) {
    bool wasComposing = g_isComposing.exchange(false, std::memory_order_acq_rel);
    AcquireSRWLockExclusive(&g_stateLock);
    ZeroMemory(g_swallowedVks, sizeof(g_swallowedVks));
    g_lastPreedit.clear();
    ReleaseSRWLockExclusive(&g_stateLock);

    if (wasComposing) {
        ParsedResponse resp;
        SendBridgeRequest(ReqOp::Clear, 0, 0, 0, resp);
        HideRimeCandidates();
    }

    g_activeEditBufferClient.store(nullptr, std::memory_order_release);
    return Host_OnFocusRemoved_Original(THIS_PASS_COMMA pContext, pArgs);
}

HRESULT IME_THISCALL EditBuf_SetEditBuffer_Hook(THIS_DECL_COMMA void* pEditBuf) {
    g_activeEditBufferClient.store(pEditBuf ? pThis : nullptr, std::memory_order_release);
    return EditBuf_SetEditBuffer_Original(THIS_PASS_COMMA pEditBuf);
}

HRESULT IME_THISCALL EditBuf_RefreshComposition_Hook(THIS_DECL_COMMA void* pPool) {
    g_activeEditBufferClient.store(pThis, std::memory_order_release);
    return EditBuf_RefreshComposition_Original(THIS_PASS_COMMA pPool);
}

HRESULT IME_THISCALL CandClient_Initialize_Hook(THIS_DECL_COMMA void* pWinClient) {
    g_activeCandidateClient.store(pThis, std::memory_order_release);
    return CandClient_Initialize_Original(THIS_PASS_COMMA pWinClient);
}

HRESULT IME_THISCALL CandClient_Uninitialize_Hook(THIS_DECL) {
    void* expected = pThis;
    g_activeCandidateClient.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    return CandClient_Uninitialize_Original(THIS_PASS);
}

HRESULT IME_THISCALL CandClient_SubmitCandidateList_Hook(
    THIS_DECL_COMMA void* pCandList,
    unsigned int listType,
    void* pHandler) {
    g_activeCandidateClient.store(pThis, std::memory_order_release);
    if (pHandler && pHandler != &g_dummyCandHandler) {
        void* oldHandler = nullptr;
        AcquireSRWLockExclusive(&g_nativeHandlerLock);
        if (pHandler != g_nativeCandHandler) {
            ComAddRef(pHandler);
            oldHandler = g_nativeCandHandler;
            g_nativeCandHandler = pHandler;
        }
        ReleaseSRWLockExclusive(&g_nativeHandlerLock);
        if (oldHandler) {
            ComRelease(oldHandler);
        }
    }
    return CandClient_SubmitCandidateList_Original(THIS_PASS_COMMA pCandList, listType, pHandler);
}

HRESULT IME_THISCALL CandClient_Hide_Hook(THIS_DECL_COMMA unsigned int listType) {
    if (!g_activeCandidateClient.load(std::memory_order_acquire)) {
        g_activeCandidateClient.store(pThis, std::memory_order_release);
    }
    return CandClient_Hide_Original(THIS_PASS_COMMA listType);
}

HRESULT IME_THISCALL CandClient_HideAll_Hook(THIS_DECL) {
    if (!g_activeCandidateClient.load(std::memory_order_acquire)) {
        g_activeCandidateClient.store(pThis, std::memory_order_release);
    }
    return CandClient_HideAll_Original(THIS_PASS);
}

HRESULT __cdecl ImeSettingHelper_SetImeOutputCharset_Hook(unsigned long charset) {
    HRESULT hr = ImeSettingHelper_SetImeOutputCharset_Original(charset);
    if (SUCCEEDED(hr)) {
        int32_t trad = (charset != 0) ? 1 : 0;
        int32_t prev = g_desiredTraditional.exchange(trad, std::memory_order_acq_rel);
        if (prev != trad) {
            Wh_Log(L"[Sync] SetImeOutputCharset(%lu) -> traditional=%d", charset, trad);
        }
    } else {
        RefreshNativeOutputCharset();
    }
    return hr;
}

HRESULT IME_THISCALL ImeConfigMgr_OnUpdate_Hook(THIS_DECL) {
    HRESULT hr = ImeConfigMgr_OnUpdate_Original(THIS_PASS);
    RefreshNativeCandidateCount();
    RefreshNativePagingAndPhraseKeys();
    RefreshNativeOutputCharset();
    return hr;
}

HRESULT IME_THISCALL ProcCtx_RefreshImeSettings_Hook(THIS_DECL) {
    g_activeProcessorContext.store(pThis, std::memory_order_release);
    HRESULT hr = ProcCtx_RefreshImeSettings_Original(THIS_PASS);
    RefreshNativeCandidateCount();
    RefreshNativePagingAndPhraseKeys();
    RefreshNativeOutputCharset();
    RefreshNativeEnglishMode(pThis, L"RefreshImeSettings");
    RefreshNativePunctuation(pThis);
    RefreshNativeFullShape(pThis);
    return hr;
}

HRESULT IME_THISCALL ProcCtx_SetConversionMode_Hook(THIS_DECL_COMMA unsigned long mode) {
    g_activeProcessorContext.store(pThis, std::memory_order_release);
    HRESULT hr = ProcCtx_SetConversionMode_Original(THIS_PASS_COMMA mode);
    // Bit 0 (0x01, IME_CMODE_NATIVE) = Chinese mode; Bit 3 (0x08, IME_CMODE_FULLSHAPE) = FullShape;
    // Bit 7 (0x80, IME_CMODE_SYMBOL) = Chinese punctuation
    UpdateNativeEnglishMode((mode & 0x01u) == 0, L"SetConversionMode");
    UpdateDesiredFullShape((mode & 0x08u) ? 1 : 0, L"SetConversionMode");
    int32_t asciiPunct = (mode & 0x80u) ? 0 : 1;
    UpdateDesiredAsciiPunct(asciiPunct, L"SetConversionMode");
    return hr;
}

HRESULT IME_THISCALL ProcCtx_ToggleInputMode_Hook(THIS_DECL_COMMA unsigned long modeFlag) {
    g_activeProcessorContext.store(pThis, std::memory_order_release);
    HRESULT hr = ProcCtx_ToggleInputMode_Original(THIS_PASS_COMMA modeFlag);
    RefreshNativeEnglishMode(pThis, L"ToggleInputMode");
    RefreshNativePunctuation(pThis);
    RefreshNativeFullShape(pThis);
    return hr;
}

HRESULT IME_THISCALL ProcCtx_SetFocus_Hook(THIS_DECL_COMMA bool hasFocus, void* pEditBufClient) {
    g_activeProcessorContext.store(pThis, std::memory_order_release);
    HRESULT hr = ProcCtx_SetFocus_Original(THIS_PASS_COMMA hasFocus, pEditBufClient);
    if (hasFocus) {
        RefreshNativeEnglishMode(pThis, L"SetFocus");
        RefreshNativePunctuation(pThis);
        RefreshNativeFullShape(pThis);
    }
    return hr;
}

// =============================================================================
// Symbol Binding & Deferred Loading
// =============================================================================

bool SetupInputServiceHooks(HMODULE hInputService) {
    if (!hInputService || g_inputServiceHooked.load(std::memory_order_acquire)) {
        return false;
    }

    AcquireSRWLockExclusive(&g_initLock);
    if (g_inputServiceHooked.load(std::memory_order_relaxed)) {
        ReleaseSRWLockExclusive(&g_initLock);
        return false;
    }

    WindhawkUtils::SYMBOL_HOOK inputServiceDllHooks[] = {
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnKeyDown(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct Windows::UI::Text::Core::ICoreTextKeyEventArgs *))",
            },
            &Host_OnKeyDown_Original,
            Host_OnKeyDown_Hook,
            false,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnKeyUp(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct Windows::UI::Text::Core::ICoreTextKeyEventArgs *))",
            },
            &Host_OnKeyUp_Original,
            Host_OnKeyUp_Hook,
            false,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::InputMethodHostTSF3::OnFocusRemoved(struct Windows::UI::Text::Core::ICoreTextInputMethodContext *,struct IInspectable *))",
            },
            &Host_OnFocusRemoved_Original,
            Host_OnFocusRemoved_Hook,
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::EditBufferClientTSF3::SetEditBuffer(struct IUnknown *))",
            },
            &EditBuf_SetEditBuffer_Original,
            EditBuf_SetEditBuffer_Hook,
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::EditBufferClientTSF3::RefreshComposition(struct IUnknown *))",
            },
            &EditBuf_RefreshComposition_Original,
            EditBuf_RefreshComposition_Hook,
            false,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::EditBufferClientTSF3::_StartComposition(void))",
            },
            &EditBuf_StartComposition_Original,
            static_cast<EditBuf_StartComposition_t>(nullptr),
            false,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::EditBufferClientTSF3::_CompleteComposition(enum Windows::UI::Text::Core::CoreTextCompositionCompleteOptions))",
            },
            &EditBuf_CompleteComposition_Original,
            static_cast<EditBuf_CompleteComposition_t>(nullptr),
            false,
        },
        {
            {
                LR"(private: long __cdecl ChxIME::EditBufferClientTSF3::_UpdateText(class std::basic_string<unsigned short,struct std::char_traits<unsigned short>,class std::allocator<unsigned short> > const &,class std::basic_string<unsigned short,struct std::char_traits<unsigned short>,class std::allocator<unsigned short> > const &))",
            },
            &EditBuf_UpdateText_Original,
            static_cast<EditBuf_UpdateText_t>(nullptr),
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::Initialize(class ICandidateWindowClient *))",
            },
            &CandClient_Initialize_Original,
            CandClient_Initialize_Hook,
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::Uninitialize(void))",
            },
            &CandClient_Uninitialize_Original,
            CandClient_Uninitialize_Hook,
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::SubmitCandidateList(struct ICandidateList *,unsigned int,struct ICandidateUIHandler2 *))",
            },
            &CandClient_SubmitCandidateList_Original,
            CandClient_SubmitCandidateList_Hook,
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::Hide(unsigned int))",
            },
            &CandClient_Hide_Original,
            CandClient_Hide_Hook,
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateClient::HideAll(void))",
            },
            &CandClient_HideAll_Original,
            CandClient_HideAll_Hook,
            false,
        },
        {
            {
                LR"(public: static long __cdecl ChxIME::CandidateList::CreateCandidateList(struct ICandidateList * *))",
                LR"(public: static long __cdecl ChxIME::CandidateList::CreateCandidateList(struct ICandidateList **))",
            },
            &CandList_Create,
            static_cast<CandList_Create_t>(nullptr),
            false,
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
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateItem::SetDisplayString(unsigned short const *))",
            },
            &CandItem_SetDisplayString,
            static_cast<CandItem_SetDisplayString_t>(nullptr),
            false,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::CandidateList::AddItem(struct ICandidateItem *))",
            },
            &CandList_AddItem,
            static_cast<CandList_AddItem_t>(nullptr),
            false,
        },
        {
            {
                LR"(long __cdecl ImeSettingHelper::GetCWCandidateCountSetting(unsigned long *))",
            },
            &ImeSettingHelper_GetCWCandidateCountSetting,
            static_cast<ImeSettingHelper_GetCWCandidateCountSetting_t>(nullptr),
            true,
        },
        {
            {
                LR"(long __cdecl ImeSettingHelper::GetCWCandidateSwitchKeySetting(unsigned long *))",
            },
            &ImeSettingHelper_GetCWCandidateSwitchKeySetting,
            static_cast<ImeSettingHelper_GetCWCandidateSwitchKeySetting_t>(nullptr),
            true,
        },
        {
            {
                LR"(long __cdecl ImeSettingHelper::GetImeSetting(enum ChxImeSettingId,unsigned long *))",
            },
            &ImeSettingHelper_GetImeSettingUlong,
            static_cast<ImeSettingHelper_GetImeSettingUlong_t>(nullptr),
            true,
        },
        {
            {
                LR"(long __cdecl ImeSettingHelper::GetImeOutputCharset(unsigned long *))",
            },
            &ImeSettingHelper_GetImeOutputCharset,
            static_cast<ImeSettingHelper_GetImeOutputCharset_t>(nullptr),
            true,
        },
        {
            {
                LR"(long __cdecl ImeSettingHelper::SetImeOutputCharset(unsigned long))",
            },
            &ImeSettingHelper_SetImeOutputCharset_Original,
            ImeSettingHelper_SetImeOutputCharset_Hook,
            true,
        },
        {
            {
                LR"(public: long __cdecl ChxIME::CImeConfigMgr::OnUpdate(void))",
            },
            &ImeConfigMgr_OnUpdate_Original,
            ImeConfigMgr_OnUpdate_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::RefreshImeSettings(void))",
            },
            &ProcCtx_RefreshImeSettings_Original,
            ProcCtx_RefreshImeSettings_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::SetConversionMode(unsigned long))",
            },
            &ProcCtx_SetConversionMode_Original,
            ProcCtx_SetConversionMode_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::ToggleInputMode(unsigned long))",
            },
            &ProcCtx_ToggleInputMode_Original,
            ProcCtx_ToggleInputMode_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::SetFocus(bool,struct ChxIME::IEditBufferClient2 *))",
            },
            &ProcCtx_SetFocus_Original,
            ProcCtx_SetFocus_Hook,
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsChinesePunctuation(void)const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsChinesePunctuation(void)const )",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsChinesePunctuation(void) const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsChinesePunctuation(void) const )",
            },
            &ProcCtx_IsChinesePunctuation,
            static_cast<ProcCtx_BoolQuery_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsFullShape(void)const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsFullShape(void)const )",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsFullShape(void) const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsFullShape(void) const )",
            },
            &ProcCtx_IsFullShape,
            static_cast<ProcCtx_BoolQuery_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsEnglishMode(void)const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsEnglishMode(void)const )",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsEnglishMode(void) const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsEnglishMode(void) const )",
            },
            &ProcCtx_IsEnglishMode,
            static_cast<ProcCtx_BoolQuery_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsPasswordInput(void)const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsPasswordInput(void)const )",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsPasswordInput(void) const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsPasswordInput(void) const )",
            },
            &ProcCtx_IsPasswordInput,
            static_cast<ProcCtx_BoolQuery_t>(nullptr),
            true,
        },
        {
            {
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsSecureMode(void)const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsSecureMode(void)const )",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsSecureMode(void) const)",
                LR"(public: virtual long __cdecl ChxIME::ProcessorContext::IsSecureMode(void) const )",
            },
            &ProcCtx_IsSecureMode,
            static_cast<ProcCtx_BoolQuery_t>(nullptr),
            true,
        },
    };

    bool ok = WindhawkUtils::HookSymbols(hInputService, inputServiceDllHooks, ARRAYSIZE(inputServiceDllHooks));
    if (ok) {
        g_inputServiceHooked.store(true, std::memory_order_release);
    }
    RefreshNativeCandidateCount();
    RefreshNativePagingAndPhraseKeys();
    RefreshNativeOutputCharset();

    Wh_Log(L"[Init] HookSymbols ok=%d | Key=%d/%d Edit=%d/%d/%d/%d Cand=%d/%d/%d/%d/%d/%d Cfg=%d/%d/%d/%d/%d/%d/%d/%d/%d/%d(n=%u,trad=%d,pg=0x%X,ph=%u)",
           ok ? 1 : 0,
           Host_OnKeyDown_Original != nullptr,
           Host_OnKeyUp_Original != nullptr,
           EditBuf_SetEditBuffer_Original != nullptr,
           EditBuf_StartComposition_Original != nullptr,
           EditBuf_UpdateText_Original != nullptr,
           EditBuf_CompleteComposition_Original != nullptr,
           CandClient_SubmitCandidateList_Original != nullptr,
           CandClient_Hide_Original != nullptr,
           CandList_Create != nullptr,
           CandItem_Create != nullptr,
           CandItem_SetDisplayString != nullptr,
           CandList_AddItem != nullptr,
           ImeSettingHelper_GetCWCandidateCountSetting != nullptr,
           ImeSettingHelper_GetCWCandidateSwitchKeySetting != nullptr,
           ImeSettingHelper_GetImeSettingUlong != nullptr,
           ImeSettingHelper_GetImeOutputCharset != nullptr,
           ImeSettingHelper_SetImeOutputCharset_Original != nullptr,
           ImeConfigMgr_OnUpdate_Original != nullptr,
           ProcCtx_RefreshImeSettings_Original != nullptr,
           ProcCtx_SetConversionMode_Original != nullptr,
           ProcCtx_ToggleInputMode_Original != nullptr,
           ProcCtx_SetFocus_Original != nullptr,
           g_desiredPageSize.load(std::memory_order_relaxed),
           g_desiredTraditional.load(std::memory_order_relaxed),
           g_nativePagingKeys.load(std::memory_order_relaxed),
           g_nativePhraseCharMode.load(std::memory_order_relaxed));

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
#ifndef _WIN64
    return FALSE;
#else
    Wh_Log(L"Init ms-pinyin-rime frontend in ctfmon.exe (PID=%lu)", GetCurrentProcessId());
    LoadSettings();

    if (HMODULE hInputService = GetModuleHandleW(L"InputService.dll")) {
        SetupInputServiceHooks(hInputService);
    } else {
        HMODULE hKernelBase = GetModuleHandleW(L"kernelbase.dll");
        if (!hKernelBase) {
            hKernelBase = GetModuleHandleW(L"kernel32.dll");
        }
        if (FARPROC pLoadLibraryExW =
                hKernelBase ? GetProcAddress(hKernelBase, "LoadLibraryExW") : nullptr) {
            WindhawkUtils::SetFunctionHook(
                reinterpret_cast<LoadLibraryExW_t>(pLoadLibraryExW),
                LoadLibraryExW_Hook,
                &LoadLibraryExW_Original);
            Wh_Log(L"[Loader] Waiting for InputService.dll via LoadLibraryExW");
        }
    }

    return TRUE;
#endif
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}

void Wh_ModBeforeUninit() {
#ifdef _WIN64
    g_settings.enabled.store(false, std::memory_order_release);
    bool wasComposing = g_isComposing.exchange(false, std::memory_order_acq_rel);

    void* pEditBuf = g_activeEditBufferClient.exchange(nullptr, std::memory_order_acq_rel);
    if (wasComposing && pEditBuf) {
        CancelCompositionViaEditBuffer(pEditBuf);
    }

    void* pNativeHandler = nullptr;
    AcquireSRWLockExclusive(&g_nativeHandlerLock);
    pNativeHandler = g_nativeCandHandler;
    g_nativeCandHandler = nullptr;
    ReleaseSRWLockExclusive(&g_nativeHandlerLock);

    void* pCandClient = g_activeCandidateClient.exchange(nullptr, std::memory_order_acq_rel);
    if (pCandClient) {
        g_lastSubmittedCandCount.store(0, std::memory_order_release);
        g_lastHighlightedIndex.store(-1, std::memory_order_release);
        g_lastCandListExhausted.store(true, std::memory_order_release);

        // Replace any cached &g_dummyCandHandler inside CandidateClient with MS Pinyin's
        // native handler (or null) before unloading the mod DLL.
        if (CandClient_SubmitCandidateList_Original && CandList_Create) {
            void* pEmptyList = nullptr;
            if (SUCCEEDED(CandList_Create(&pEmptyList)) && pEmptyList) {
                CandClient_SubmitCandidateList_Original(pCandClient, pEmptyList, 0, pNativeHandler);
                ComRelease(pEmptyList);
            }
        }

        if (CandClient_HideAll_Original) {
            CandClient_HideAll_Original(pCandClient);
        } else if (CandClient_Hide_Original) {
            CandClient_Hide_Original(pCandClient, 0);
        }
    }

    if (pNativeHandler) {
        ComRelease(pNativeHandler);
    }

    if (wasComposing) {
        ParsedResponse resp;
        SendBridgeRequest(ReqOp::Clear, 0, 0, 0, resp);
    }
#endif
}

void Wh_ModUninit() {
    Wh_Log(L"Uninit ms-pinyin-rime frontend in ctfmon.exe (PID=%lu)", GetCurrentProcessId());
    void* leftoverHandler = nullptr;
    AcquireSRWLockExclusive(&g_nativeHandlerLock);
    leftoverHandler = g_nativeCandHandler;
    g_nativeCandHandler = nullptr;
    ReleaseSRWLockExclusive(&g_nativeHandlerLock);
    if (leftoverHandler) {
        ComRelease(leftoverHandler);
    }
    AcquireSRWLockExclusive(&g_pipeLock);
    ClosePipeLocked(false);
    if (g_hPipeIoEvent) {
        CloseHandle(g_hPipeIoEvent);
        g_hPipeIoEvent = nullptr;
    }
    ReleaseSRWLockExclusive(&g_pipeLock);
}
