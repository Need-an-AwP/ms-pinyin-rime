// ==WindhawkMod==
// @id              ms-pinyin-rime-bridge
// @name            微软拼音 Rime 桥接后端 (MS Pinyin Rime Bridge)
// @description     Windhawk Tool Mod：在独立隔离进程中托管 librime (雾凇词库)，通过本机 Named Pipe 为 ms-pinyin-rime 前端 Mod 提供查词、选词与部署服务
// @version         0.1.0
// @author          You
// @include         windhawk.exe
// @compilerOptions -luser32 -lshell32 -ladvapi32 -lole32 -lruntimeobject -lwindowsapp -luuid
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# 微软拼音 Rime 桥接后端 (`ms-pinyin-rime-bridge`)

本 Mod 采用 Windhawk **Tool Mod** 模式，运行在独立的 `windhawk.exe -tool-mod` 隔离进程中：
- 引擎 `rime.dll` 与日志统一存放在 Windhawk 分配的 Mod 专属目录（`Wh_GetModStoragePath()`），卸载 Mod 时自动清理，不污染 `Program Files` 与 `%APPDATA%`。
- 首次启用时自动从官方源下载并部署预编译 `librime`（`github.com/rime/librime`）、完整雾凇词库（`github.com/iDvel/rime-ice`）与 OpenCC 繁简字典（`github.com/BYVoid/OpenCC`），无需手动安装 Git 或运行脚本。
- 创建本机 Named Pipe `\\.\pipe\ms-pinyin-rime`，响应前端 Mod `ms-pinyin-rime` 的按键、选词、翻页、以词定字与状态同步请求。

## 使用方法
1. 启用本 Mod 后等待首次自动下载与部署完成（会有系统通知提示，期间键盘自动走原生微软拼音）。
2. 若已有自己的 Rime 配置目录（如 `%APPDATA%\Rime` 或自建 `rime-ice` 目录），可在 **Settings** 中填写 `userDataDir` 直接复用。
3. 修改配置或词库后，直接禁用再启用本 Mod 即可触发增量检查生效（出错会弹出系统通知提示）。
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- userDataDir: ""
  $name: Rime 用户数据目录 (留空使用内置雾凇词库)
  $description: 留空自动使用 Mod 专属目录中的默认雾凇词库；老用户可直接填 %APPDATA%\Rime 或自己的 rime-ice 目录
- sharedDataDir: ""
  $name: Rime 共享数据目录 (可选，留空同用户数据目录)
  $description: 仅在使用小狼毫等 shared/user 分离目录时填写，单目录 rime-ice 保持留空即可
- schemaId: rime_ice
  $name: 默认输入方案 ID
  $description: 例如 rime_ice（雾凇全拼）
- autoUpdateRimeIce: false
  $name: 启动时检查雾凇词库更新
  $description: 仅使用默认内置词库时生效；后台按 commit 哈希校验并增量更新，保留用户词频与 custom_phrase.txt（仅记录日志，不弹窗）
- logVerbose: false
  $name: 记录详细按键与候选日志
  $description: 调试用，日常使用建议关闭
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>

#include <winrt/base.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// =============================================================================
// Inlined librime 1.18.0 C API Definitions (exact ABI from rime_api.h)
// =============================================================================

extern "C" {

#ifndef Bool
#define Bool int
#endif

typedef uintptr_t RimeSessionId;

#define RIME_STRUCT_INIT(Type, var) \
    ((var).data_size = static_cast<int>(sizeof(Type) - sizeof((var).data_size)))
#define RIME_STRUCT(Type, var) \
    Type var = {};             \
    RIME_STRUCT_INIT(Type, var)

typedef struct rime_traits_t {
    int data_size;
    const char* shared_data_dir;
    const char* user_data_dir;
    const char* distribution_name;
    const char* distribution_code_name;
    const char* distribution_version;
    const char* app_name;
    const char** modules;
    int min_log_level;
    const char* log_dir;
    const char* prebuilt_data_dir;
    const char* staging_dir;
} RimeTraits;

typedef struct {
    int length;
    int cursor_pos;
    int sel_start;
    int sel_end;
    char* preedit;
} RimeComposition;

typedef struct rime_candidate_t {
    char* text;
    char* comment;
    void* reserved;
} RimeCandidate;

typedef struct {
    int page_size;
    int page_no;
    Bool is_last_page;
    int highlighted_candidate_index;
    int num_candidates;
    RimeCandidate* candidates;
    char* select_keys;
} RimeMenu;

typedef struct rime_commit_t {
    int data_size;
    char* text;
} RimeCommit;

typedef struct rime_context_t {
    int data_size;
    RimeComposition composition;
    RimeMenu menu;
    char* commit_text_preview;
    char** select_labels;
} RimeContext;

typedef struct rime_candidate_preview_t {
    int data_size;
    char* text_before_selection;
    char* selected_text;
    char* text_after_selection;
} RimeCandidatePreview;

typedef struct rime_status_t {
    int data_size;
    char* schema_id;
    char* schema_name;
    Bool is_disabled;
    Bool is_composing;
    Bool is_ascii_mode;
    Bool is_full_shape;
    Bool is_simplified;
    Bool is_traditional;
    Bool is_ascii_punct;
} RimeStatus;

typedef struct rime_candidate_list_iterator_t {
    void* ptr;
    int index;
    RimeCandidate candidate;
} RimeCandidateListIterator;

typedef struct rime_config_t {
    void* ptr;
} RimeConfig;

typedef struct rime_config_iterator_t {
    void* list;
    void* map;
    int index;
    const char* key;
    const char* path;
} RimeConfigIterator;

typedef struct rime_schema_list_item_t {
    char* schema_id;
    char* name;
    void* reserved;
} RimeSchemaListItem;

typedef struct rime_schema_list_t {
    size_t size;
    RimeSchemaListItem* list;
} RimeSchemaList;

typedef struct rime_string_slice_t {
    const char* str;
    size_t length;
} RimeStringSlice;

typedef void (*RimeNotificationHandler)(void* context_object,
                                        RimeSessionId session_id,
                                        const char* message_type,
                                        const char* message_value);

typedef struct rime_custom_api_t {
    int data_size;
} RimeCustomApi;

typedef struct rime_module_t {
    int data_size;
    const char* module_name;
    void (*initialize)(void);
    void (*finalize)(void);
    RimeCustomApi* (*get_api)(void);
} RimeModule;

typedef struct rime_api_t {
    int data_size;
    void (*setup)(RimeTraits* traits);
    void (*set_notification_handler)(RimeNotificationHandler handler, void* context_object);
    void (*initialize)(RimeTraits* traits);
    void (*finalize)(void);
    Bool (*start_maintenance)(Bool full_check);
    Bool (*is_maintenance_mode)(void);
    void (*join_maintenance_thread)(void);
    void (*deployer_initialize)(RimeTraits* traits);
    Bool (*prebuild)(void);
    Bool (*deploy)(void);
    Bool (*deploy_schema)(const char* schema_file);
    Bool (*deploy_config_file)(const char* file_name, const char* version_key);
    Bool (*sync_user_data)(void);
    RimeSessionId (*create_session)(void);
    Bool (*find_session)(RimeSessionId session_id);
    Bool (*destroy_session)(RimeSessionId session_id);
    void (*cleanup_stale_sessions)(void);
    void (*cleanup_all_sessions)(void);
    Bool (*process_key)(RimeSessionId session_id, int keycode, int mask);
    Bool (*commit_composition)(RimeSessionId session_id);
    void (*clear_composition)(RimeSessionId session_id);
    Bool (*get_commit)(RimeSessionId session_id, RimeCommit* commit);
    Bool (*free_commit)(RimeCommit* commit);
    Bool (*get_context)(RimeSessionId session_id, RimeContext* context);
    Bool (*free_context)(RimeContext* ctx);
    Bool (*get_status)(RimeSessionId session_id, RimeStatus* status);
    Bool (*free_status)(RimeStatus* status);
    void (*set_option)(RimeSessionId session_id, const char* option, Bool value);
    Bool (*get_option)(RimeSessionId session_id, const char* option);
    void (*set_property)(RimeSessionId session_id, const char* prop, const char* value);
    Bool (*get_property)(RimeSessionId session_id, const char* prop, char* value, size_t buffer_size);
    Bool (*get_schema_list)(RimeSchemaList* schema_list);
    void (*free_schema_list)(RimeSchemaList* schema_list);
    Bool (*get_current_schema)(RimeSessionId session_id, char* schema_id, size_t buffer_size);
    Bool (*select_schema)(RimeSessionId session_id, const char* schema_id);
    Bool (*schema_open)(const char* schema_id, RimeConfig* config);
    Bool (*config_open)(const char* config_id, RimeConfig* config);
    Bool (*config_close)(RimeConfig* config);
    Bool (*config_get_bool)(RimeConfig* config, const char* key, Bool* value);
    Bool (*config_get_int)(RimeConfig* config, const char* key, int* value);
    Bool (*config_get_double)(RimeConfig* config, const char* key, double* value);
    Bool (*config_get_string)(RimeConfig* config, const char* key, char* value, size_t buffer_size);
    const char* (*config_get_cstring)(RimeConfig* config, const char* key);
    Bool (*config_update_signature)(RimeConfig* config, const char* signer);
    Bool (*config_begin_map)(RimeConfigIterator* iterator, RimeConfig* config, const char* key);
    Bool (*config_next)(RimeConfigIterator* iterator);
    void (*config_end)(RimeConfigIterator* iterator);
    Bool (*simulate_key_sequence)(RimeSessionId session_id, const char* key_sequence);
    Bool (*register_module)(RimeModule* module);
    RimeModule* (*find_module)(const char* module_name);
    Bool (*run_task)(const char* task_name);
    const char* (*get_shared_data_dir)(void);
    const char* (*get_user_data_dir)(void);
    const char* (*get_sync_dir)(void);
    const char* (*get_user_id)(void);
    void (*get_user_data_sync_dir)(char* dir, size_t buffer_size);
    Bool (*config_init)(RimeConfig* config);
    Bool (*config_load_string)(RimeConfig* config, const char* yaml);
    Bool (*config_set_bool)(RimeConfig* config, const char* key, Bool value);
    Bool (*config_set_int)(RimeConfig* config, const char* key, int value);
    Bool (*config_set_double)(RimeConfig* config, const char* key, double value);
    Bool (*config_set_string)(RimeConfig* config, const char* key, const char* value);
    Bool (*config_get_item)(RimeConfig* config, const char* key, RimeConfig* value);
    Bool (*config_set_item)(RimeConfig* config, const char* key, RimeConfig* value);
    Bool (*config_clear)(RimeConfig* config, const char* key);
    Bool (*config_create_list)(RimeConfig* config, const char* key);
    Bool (*config_create_map)(RimeConfig* config, const char* key);
    size_t (*config_list_size)(RimeConfig* config, const char* key);
    Bool (*config_begin_list)(RimeConfigIterator* iterator, RimeConfig* config, const char* key);
    const char* (*get_input)(RimeSessionId session_id);
    size_t (*get_caret_pos)(RimeSessionId session_id);
    Bool (*select_candidate)(RimeSessionId session_id, size_t index);
    const char* (*get_version)(void);
    void (*set_caret_pos)(RimeSessionId session_id, size_t caret_pos);
    Bool (*select_candidate_on_current_page)(RimeSessionId session_id, size_t index);
    Bool (*candidate_list_begin)(RimeSessionId session_id, RimeCandidateListIterator* iterator);
    Bool (*candidate_list_next)(RimeCandidateListIterator* iterator);
    void (*candidate_list_end)(RimeCandidateListIterator* iterator);
    Bool (*user_config_open)(const char* config_id, RimeConfig* config);
    Bool (*candidate_list_from_index)(RimeSessionId session_id, RimeCandidateListIterator* iterator, int index);
    const char* (*get_prebuilt_data_dir)(void);
    const char* (*get_staging_dir)(void);
    void (*commit_proto)(RimeSessionId session_id, void* commit_builder);
    void (*context_proto)(RimeSessionId session_id, void* context_builder);
    void (*status_proto)(RimeSessionId session_id, void* status_builder);
    const char* (*get_state_label)(RimeSessionId session_id, const char* option_name, Bool state);
    Bool (*delete_candidate)(RimeSessionId session_id, size_t index);
    Bool (*delete_candidate_on_current_page)(RimeSessionId session_id, size_t index);
    RimeStringSlice (*get_state_label_abbreviated)(RimeSessionId session_id, const char* option_name, Bool state, Bool abbreviated);
    Bool (*set_input)(RimeSessionId session_id, const char* input);
    void (*get_shared_data_dir_s)(char* dir, size_t buffer_size);
    void (*get_user_data_dir_s)(char* dir, size_t buffer_size);
    void (*get_prebuilt_data_dir_s)(char* dir, size_t buffer_size);
    void (*get_staging_dir_s)(char* dir, size_t buffer_size);
    void (*get_sync_dir_s)(char* dir, size_t buffer_size);
    Bool (*highlight_candidate)(RimeSessionId session_id, size_t index);
    Bool (*highlight_candidate_on_current_page)(RimeSessionId session_id, size_t index);
    Bool (*change_page)(RimeSessionId session_id, Bool backward);
    Bool (*get_candidate_preview)(RimeSessionId session_id, RimeCandidatePreview* preview);
    Bool (*free_candidate_preview)(RimeCandidatePreview* preview);
} RimeApi;

}  // extern "C"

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
    uint32_t arg1;  // Key: keysym | Select: 0-based index on current page
    uint32_t arg2;  // Key: rime modifier mask
    uint32_t arg3;  // Key: Windows VK (debug/info)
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

// =============================================================================
// Helpers
// =============================================================================

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                  nullptr, 0, nullptr, nullptr);
    if (len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const char* s) {
    if (!s || !*s) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (len <= 1) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), len);
    return out;
}

std::wstring TrimTrailingSlashes(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) {
        path.pop_back();
    }
    return path;
}

// =============================================================================
// Settings & Global State
// =============================================================================

struct BridgeSettings {
    std::wstring storageDir;
    std::wstring userSid;
    std::wstring userStorageDir;
    std::wstring stagingDir;
    std::wstring logDir;
    std::wstring userDataDir;
    std::wstring sharedDataDir;
    bool useDefaultDataDir = true;
    std::string schemaId;
    bool autoUpdateRimeIce = false;
    bool logVerbose = false;
};

SRWLOCK g_rimeLock = SRWLOCK_INIT;
BridgeSettings g_settings;
std::atomic<bool> g_logVerbose{false};
std::atomic<bool> g_stopRequested{false};
std::atomic<bool> g_deployFailed{false};
std::atomic<bool> g_reinitRequested{false};
HANDLE g_stopEvent = nullptr;
HANDLE g_reinitEvent = nullptr;
HANDLE g_serverThread = nullptr;
HANDLE g_updateThread = nullptr;

HMODULE g_hRimeDll = nullptr;
RimeApi* g_rimeApi = nullptr;
RimeSessionId g_sessionId = 0;
std::atomic<bool> g_rimeReady{false};
bool g_setupCalled = false;
int g_desiredPageSize = 0;
int g_appliedPageSize = 0;
uint32_t g_syncedOptValidMask = 0;
uint32_t g_syncedOptValueMask = 0;
constexpr int kDefaultCandFetchLimit = 50;
constexpr int kMaxCandFetchLimit = 300;
int g_candFetchLimit = kDefaultCandFetchLimit;
std::string g_lastPreeditUtf8;

std::string g_sharedDataDirUtf8;
std::string g_userDataDirUtf8;
std::string g_stagingDirUtf8;
std::string g_logDirUtf8;

bool IsChineseUiLanguage() {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
}

std::wstring L10n(const wchar_t* en, const wchar_t* zh) {
    return IsChineseUiLanguage() ? zh : en;
}

std::wstring GetCurrentUserSidString() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return {};
    }
    DWORD needed = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(hToken);
        return {};
    }
    std::vector<uint8_t> buf(needed);
    BOOL ok = GetTokenInformation(hToken, TokenUser, buf.data(), needed, &needed);
    CloseHandle(hToken);
    if (!ok) {
        return {};
    }
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sidStr) || !sidStr) {
        return {};
    }
    std::wstring result(sidStr);
    LocalFree(sidStr);
    return result;
}

bool ComputeFileHandleSha256Hex(HANDLE hFile, std::string& outHexLower) {
    outHexLower.clear();
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(hFile, zero, nullptr, FILE_BEGIN)) {
        return false;
    }

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        DWORD objLen = 0;
        DWORD hashLen = 0;
        DWORD cbData = 0;
        if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                              sizeof(objLen), &cbData, 0) == 0 &&
            BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen),
                              sizeof(hashLen), &cbData, 0) == 0 &&
            hashLen == 32) {
            std::vector<uint8_t> hashObj(objLen);
            if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
                std::vector<uint8_t> chunk(65536);
                DWORD bytesRead = 0;
                bool readOk = true;
                while (true) {
                    if (!ReadFile(hFile, chunk.data(), static_cast<DWORD>(chunk.size()), &bytesRead, nullptr)) {
                        readOk = false;
                        break;
                    }
                    if (bytesRead == 0) {
                        break;
                    }
                    if (BCryptHashData(hHash, chunk.data(), bytesRead, 0) != 0) {
                        readOk = false;
                        break;
                    }
                }
                if (readOk) {
                    uint8_t digest[32] = {};
                    if (BCryptFinishHash(hHash, digest, sizeof(digest), 0) == 0) {
                        static constexpr char kHex[] = "0123456789abcdef";
                        outHexLower.resize(64);
                        for (size_t i = 0; i < 32; ++i) {
                            outHexLower[i * 2] = kHex[(digest[i] >> 4) & 0xF];
                            outHexLower[i * 2 + 1] = kHex[digest[i] & 0xF];
                        }
                        ok = true;
                    }
                }
                BCryptDestroyHash(hHash);
            }
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    return ok;
}

bool ComputeFileSha256Hex(const std::wstring& path, std::string& outHexLower) {
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        outHexLower.clear();
        return false;
    }
    bool ok = ComputeFileHandleSha256Hex(hFile, outHexLower);
    CloseHandle(hFile);
    return ok;
}

bool VerifyFileHandleSha256(HANDLE hFile, const std::wstring& label, const char* expectedHexLower) {
    if (!expectedHexLower || strlen(expectedHexLower) != 64) {
        return false;
    }
    std::string actual;
    if (!ComputeFileHandleSha256Hex(hFile, actual)) {
        Wh_Log(L"[Verify] Failed to compute SHA-256 for '%s'", label.c_str());
        return false;
    }
    if (_stricmp(actual.c_str(), expectedHexLower) != 0) {
        Wh_Log(L"[Verify] SHA-256 mismatch for '%s': expected=%s actual=%s",
               label.c_str(),
               Utf8ToWide(expectedHexLower).c_str(),
               Utf8ToWide(actual.c_str()).c_str());
        return false;
    }
    return true;
}

bool VerifyFileSha256(const std::wstring& path, const char* expectedHexLower) {
    if (!expectedHexLower || strlen(expectedHexLower) != 64) {
        return false;
    }
    std::string actual;
    if (!ComputeFileSha256Hex(path, actual)) {
        Wh_Log(L"[Verify] Failed to compute SHA-256 for '%s'", path.c_str());
        return false;
    }
    if (_stricmp(actual.c_str(), expectedHexLower) != 0) {
        Wh_Log(L"[Verify] SHA-256 mismatch for '%s': expected=%s actual=%s",
               path.c_str(),
               Utf8ToWide(expectedHexLower).c_str(),
               Utf8ToWide(actual.c_str()).c_str());
        return false;
    }
    return true;
}

bool PatchBuiltSchemaPageSize(const BridgeSettings& cfg, int pageSize) {
    if (pageSize < 1 || pageSize > 10 || cfg.schemaId.empty() || cfg.stagingDir.empty()) {
        return false;
    }
    std::wstring schemaPath =
        cfg.stagingDir + L"\\" + Utf8ToWide(cfg.schemaId.c_str()) + L".schema.yaml";

    HANDLE hRead = CreateFileW(schemaPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hRead == INVALID_HANDLE_VALUE) {
        Wh_Log(L"[Rime] PatchBuiltSchemaPageSize: cannot open '%s' err=%lu",
               schemaPath.c_str(), GetLastError());
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hRead, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 8 * 1024 * 1024) {
        CloseHandle(hRead);
        return false;
    }

    std::string content(static_cast<size_t>(fileSize.QuadPart), '\0');
    DWORD bytesRead = 0;
    BOOL readOk = ReadFile(hRead, content.data(), static_cast<DWORD>(content.size()), &bytesRead, nullptr);
    CloseHandle(hRead);
    if (!readOk || bytesRead != content.size()) {
        return false;
    }

    // Detect line ending style
    const std::string nl = (content.find("\r\n") != std::string::npos) ? "\r\n" : "\n";
    const std::string newPageLine = "  page_size: " + std::to_string(pageSize);

    // Find top-level "menu:" section and replace its "  page_size:" line
    bool replaced = false;
    size_t pos = 0;
    while (pos < content.size()) {
        size_t lineEnd = content.find('\n', pos);
        size_t nextPos = (lineEnd == std::string::npos) ? content.size() : (lineEnd + 1);
        size_t trimmedEnd = (lineEnd == std::string::npos) ? content.size() : lineEnd;
        if (trimmedEnd > pos && content[trimmedEnd - 1] == '\r') {
            --trimmedEnd;
        }
        if (content.compare(pos, trimmedEnd - pos, "menu:") == 0) {
            size_t subPos = nextPos;
            while (subPos < content.size()) {
                size_t subEnd = content.find('\n', subPos);
                size_t subNext = (subEnd == std::string::npos) ? content.size() : (subEnd + 1);
                size_t subTrim = (subEnd == std::string::npos) ? content.size() : subEnd;
                if (subTrim > subPos && content[subTrim - 1] == '\r') {
                    --subTrim;
                }
                // Stop if we leave the indented menu: block
                if (subTrim > subPos && content[subPos] != ' ' && content[subPos] != '\t' && content[subPos] != '#') {
                    break;
                }
                if (subTrim - subPos >= 12 && content.compare(subPos, 12, "  page_size:") == 0) {
                    content.replace(subPos, subTrim - subPos, newPageLine);
                    replaced = true;
                    break;
                }
                subPos = subNext;
            }
            if (!replaced) {
                content.insert(nextPos, newPageLine + nl);
                replaced = true;
            }
            break;
        }
        pos = nextPos;
    }

    if (!replaced) {
        if (!content.empty() && content.back() != '\n') {
            content += nl;
        }
        content += "menu:" + nl + newPageLine + nl;
    }

    HANDLE hWrite = CreateFileW(schemaPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hWrite == INVALID_HANDLE_VALUE) {
        Wh_Log(L"[Rime] PatchBuiltSchemaPageSize: cannot write '%s' err=%lu",
               schemaPath.c_str(), GetLastError());
        return false;
    }
    DWORD bytesWritten = 0;
    BOOL writeOk = WriteFile(hWrite, content.data(), static_cast<DWORD>(content.size()), &bytesWritten, nullptr);
    CloseHandle(hWrite);
    return writeOk && bytesWritten == content.size();
}

void ApplySyncedOptionsLocked() {
    if (!g_rimeApi || !g_sessionId || !g_rimeApi->set_option) {
        return;
    }
    if (g_syncedOptValidMask & kOptTraditional) {
        g_rimeApi->set_option(g_sessionId, "traditionalization",
                              (g_syncedOptValueMask & kOptTraditional) ? 1 : 0);
    }
    if (g_syncedOptValidMask & kOptAsciiPunct) {
        g_rimeApi->set_option(g_sessionId, "ascii_punct",
                              (g_syncedOptValueMask & kOptAsciiPunct) ? 1 : 0);
    }
    if (g_syncedOptValidMask & kOptFullShape) {
        g_rimeApi->set_option(g_sessionId, "full_shape",
                              (g_syncedOptValueMask & kOptFullShape) ? 1 : 0);
    }
}

bool RecreateSessionLocked(const BridgeSettings& cfg) {
    if (!g_rimeApi) {
        return false;
    }
    if (g_sessionId && g_rimeApi->destroy_session) {
        g_rimeApi->destroy_session(g_sessionId);
        g_sessionId = 0;
    }
    g_sessionId = g_rimeApi->create_session();
    if (!g_sessionId) {
        Wh_Log(L"[Rime] create_session() failed");
        return false;
    }
    if (!cfg.schemaId.empty() && g_rimeApi->select_schema) {
        Bool selOk = g_rimeApi->select_schema(g_sessionId, cfg.schemaId.c_str());
        Wh_Log(L"[Rime] select_schema('%s') -> %d", Utf8ToWide(cfg.schemaId.c_str()).c_str(), selOk);
    }
    if (g_rimeApi->set_option) {
        g_rimeApi->set_option(g_sessionId, "ascii_mode", 0);
    }
    ApplySyncedOptionsLocked();
    return true;
}

struct ToastPayload {
    std::wstring title;
    std::wstring body;
    bool isError = true;
};

uint64_t GetFileSizeU64(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return 0;
    }
    ULARGE_INTEGER sz{};
    sz.LowPart = fad.nFileSizeLow;
    sz.HighPart = fad.nFileSizeHigh;
    return sz.QuadPart;
}

std::wstring ReadFirstErrorLineFromOffset(const std::wstring& path, uint64_t offset) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    LARGE_INTEGER li{};
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
        CloseHandle(h);
        return {};
    }
    char buf[512] = {};
    DWORD read = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr);
    CloseHandle(h);
    if (!ok || read == 0) {
        return {};
    }
    std::string text(buf, read);
    size_t nl = text.find_first_of("\r\n");
    if (nl != std::string::npos) {
        text.resize(nl);
    }
    // Strip leading "[timestamp] [app] [error] [file:line] " prefix if present to keep toast concise
    size_t errTag = text.find("[error] ");
    if (errTag != std::string::npos) {
        size_t afterFile = text.find("] ", errTag + 8);
        if (afterFile != std::string::npos && afterFile + 2 < text.size()) {
            text = text.substr(afterFile + 2);
        }
    }
    std::wstring w = Utf8ToWide(text.c_str());
    if (w.size() > 180) {
        w.resize(177);
        w += L"...";
    }
    return w;
}

constexpr wchar_t kToastAumid[] = L"RamenSoftware.Windhawk";

SRWLOCK g_toastLock = SRWLOCK_INIT;
SRWLOCK g_toastThreadsLock = SRWLOCK_INIT;
std::vector<HANDLE> g_toastThreads;

std::wstring XmlEscape(const std::wstring& text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        switch (ch) {
            case L'&': out += L"&amp;"; break;
            case L'<': out += L"&lt;"; break;
            case L'>': out += L"&gt;"; break;
            case L'"': out += L"&quot;"; break;
            case L'\'': out += L"&apos;"; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

DWORD WINAPI ToastThreadProc(LPVOID param) {
    ToastPayload* payload = reinterpret_cast<ToastPayload*>(param);
    if (!payload) {
        return 0;
    }

    AcquireSRWLockExclusive(&g_toastLock);
    bool aptInited = false;
    bool toastShown = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        aptInited = true;

        std::wstring xml =
            L"<toast><visual><binding template=\"ToastGeneric\"><text>" +
            XmlEscape(payload->title) + L"</text><text>" +
            XmlEscape(payload->body) + L"</text></binding></visual></toast>";

        winrt::Windows::Data::Xml::Dom::XmlDocument doc;
        doc.LoadXml(xml);
        winrt::Windows::UI::Notifications::ToastNotification toast(doc);
        winrt::Windows::UI::Notifications::ToastNotificationManager::CreateToastNotifier(
            kToastAumid)
            .Show(toast);
        toastShown = true;

        Wh_Log(L"[Toast] Shown via WinRT AUMID='%s' isError=%d title='%s'",
               kToastAumid, payload->isError ? 1 : 0, payload->title.c_str());
    } catch (const winrt::hresult_error& ex) {
        Wh_Log(L"[Toast] WinRT error 0x%08lx: %s (title='%s')",
               static_cast<unsigned long>(ex.code().value),
               ex.message().c_str(), payload->title.c_str());
    } catch (...) {
        Wh_Log(L"[Toast] Unknown exception (title='%s')", payload->title.c_str());
    }

    if (aptInited) {
        // Clear C++/WinRT's process-global activation factory cache before tearing down
        // the MTA, otherwise subsequent toast threads reuse stale disconnected proxies.
        winrt::clear_factory_cache();
        winrt::uninit_apartment();
    }
    ReleaseSRWLockExclusive(&g_toastLock);

    if (!toastShown && payload->isError && !g_stopRequested.load(std::memory_order_acquire)) {
        MessageBoxW(nullptr, payload->body.c_str(), payload->title.c_str(),
                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }

    delete payload;
    return 0;
}

void ReapFinishedToastThreadsLocked() {
    auto it = g_toastThreads.begin();
    while (it != g_toastThreads.end()) {
        if (WaitForSingleObject(*it, 0) == WAIT_OBJECT_0) {
            CloseHandle(*it);
            it = g_toastThreads.erase(it);
        } else {
            ++it;
        }
    }
}

void ShowToast(const std::wstring& title, const std::wstring& body, bool isError) {
    auto* payload = new ToastPayload{title, body, isError};
    HANDLE hThread = CreateThread(nullptr, 0, ToastThreadProc, payload, 0, nullptr);
    if (hThread) {
        AcquireSRWLockExclusive(&g_toastThreadsLock);
        ReapFinishedToastThreadsLocked();
        g_toastThreads.push_back(hThread);
        ReleaseSRWLockExclusive(&g_toastThreadsLock);
    } else {
        delete payload;
    }
}

void WaitForToastThreads() {
    std::vector<HANDLE> handles;
    AcquireSRWLockExclusive(&g_toastThreadsLock);
    handles.swap(g_toastThreads);
    ReleaseSRWLockExclusive(&g_toastThreadsLock);

    for (HANDLE h : handles) {
        WaitForSingleObject(h, 2000);
        CloseHandle(h);
    }
}

void ShowErrorToast(const std::wstring& title, const std::wstring& body) {
    ShowToast(title, body, true);
}

// =============================================================================
// Filesystem & First-Run Official Asset Bootstrap (librime + rime-ice + OpenCC)
// =============================================================================

constexpr wchar_t kLibrimeVersion[] = L"1.18.0";
#ifdef _WIN64
constexpr char kLibrimeArchiveSha256[] =
    "a10f0adabbe4aff889ce9555f9ebea9857d2ce565e25246efe9c9d878d3cbad7";
constexpr char kLibrimeDllSha256[] =
    "61f5793a3dffd532b06cd9aef4db0314c4abcbf75d007e4b4da813bd910c7e62";
#else
constexpr char kLibrimeArchiveSha256[] =
    "ca1d010cad49205b31f0c13e0357f458cfd98cca47a65a65345a356c66009e0f";
constexpr char kLibrimeDllSha256[] =
    "5ad63729cc608b56db399db3d7fa697c56fb8bd878590bd8ef506193dcfae9f8";
#endif
constexpr wchar_t kPinnedRimeIceCommit[] = L"a324536f15d62f0f46315c4ee93f58d01d294342";
constexpr char kPinnedRimeIceZipSha256[] =
    "e633e0209b36caf537da75dcb17d77e684af623a4347b0066b65fe2327c74fe5";
constexpr wchar_t kPinnedOpenCcCommit[] = L"f1b731286914cacc4cd0c3ce636feaa8f186929a";
constexpr char kOpenCcSTPhrasesSha256[] =
    "bc9a3b950bb5a272134f35f6989dae9e62c322373cceab36bdf470bed248f050";
constexpr char kOpenCcSTCharactersSha256[] =
    "12db6e837e7c68a3055360aa7cb49e80e23e0ea4704fdce78a7ccda3730b4016";
constexpr wchar_t kRimeIceCommitValueName[] = L"rimeIceCommit";

std::wstring GetRimeIceCommitValueName(const std::wstring& userSid) {
    if (userSid.empty()) {
        return kRimeIceCommitValueName;
    }
    return std::wstring(kRimeIceCommitValueName) + L"_" + userSid;
}

bool IsHexChar(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

// Fetch latest commit SHA from GitHub API (returns empty on network error or 403/429 rate limit)
std::wstring FetchLatestRimeIceCommitSha() {
    constexpr wchar_t kApiUrl[] = L"https://api.github.com/repos/iDvel/rime-ice/commits/main";
    Wh_Log(L"[Update] Checking latest commit via %s", kApiUrl);
    const WH_URL_CONTENT* content = Wh_GetUrlContent(kApiUrl, nullptr);
    if (!content) {
        Wh_Log(L"[Update] GitHub API request failed (null response), skipping");
        return {};
    }
    int status = content->statusCode;
    std::string body;
    if (status == 200 && content->data && content->length > 0) {
        size_t copyLen = (content->length < 4096) ? content->length : 4096;
        body.assign(content->data, copyLen);
    }
    Wh_FreeUrlContent(content);

    if (status != 200) {
        Wh_Log(L"[Update] GitHub API returned HTTP %d (rate-limited or unavailable), skipping", status);
        return {};
    }

    size_t keyPos = body.find("\"sha\"");
    if (keyPos == std::string::npos) {
        Wh_Log(L"[Update] Failed to parse commit sha from GitHub API response (missing key)");
        return {};
    }
    size_t colonPos = body.find(':', keyPos + 5);
    if (colonPos == std::string::npos) {
        Wh_Log(L"[Update] Failed to parse commit sha from GitHub API response (missing colon)");
        return {};
    }
    size_t quoteStart = body.find('"', colonPos + 1);
    if (quoteStart == std::string::npos || quoteStart + 41 > body.size()) {
        Wh_Log(L"[Update] Failed to parse commit sha from GitHub API response (truncated value)");
        return {};
    }
    std::string sha = body.substr(quoteStart + 1, 40);
    for (char ch : sha) {
        if (!IsHexChar(ch)) {
            Wh_Log(L"[Update] Failed to parse commit sha from GitHub API response (invalid hex)");
            return {};
        }
    }
    std::wstring wSha = Utf8ToWide(sha.c_str());
    Wh_Log(L"[Update] Remote latest commit: %.*s", 7, wSha.c_str());
    return wSha;
}

bool ValidateRimeIceExtractedDir(const std::wstring& dir) {
    const wchar_t* requiredFiles[] = {
        L"default.yaml",
        L"rime_ice.schema.yaml",
        L"rime_ice.dict.yaml",
        L"cn_dicts\\8105.dict.yaml",
        L"cn_dicts\\base.dict.yaml",
    };
    for (const wchar_t* rel : requiredFiles) {
        if (GetFileAttributesW((dir + L"\\" + rel).c_str()) == INVALID_FILE_ATTRIBUTES) {
            Wh_Log(L"[Update] Missing required file in snapshot: %s", rel);
            return false;
        }
    }
    return true;
}

std::wstring FindSingleExtractedSubdir(const std::wstring& extractDir) {
    std::wstring innerDir;
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((extractDir + L"\\*").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                wcscmp(fd.cFileName, L".") != 0 &&
                wcscmp(fd.cFileName, L"..") != 0) {
                innerDir = extractDir + L"\\" + fd.cFileName;
                break;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    return innerDir;
}

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring ExpandEnvPath(const std::wstring& raw) {
    if (raw.empty()) {
        return {};
    }
    DWORD need = ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
    if (need == 0 || need > 32768) {
        return TrimTrailingSlashes(raw);
    }
    std::wstring out(need, L'\0');
    DWORD got = ExpandEnvironmentStringsW(raw.c_str(), out.data(), need);
    if (got == 0) {
        return TrimTrailingSlashes(raw);
    }
    if (!out.empty() && out.back() == L'\0') {
        out.pop_back();
    }
    return TrimTrailingSlashes(out);
}

std::wstring GetModStorageDir() {
    wchar_t buf[MAX_PATH] = {};
    if (Wh_GetModStoragePath(buf, ARRAYSIZE(buf)) > 0 && buf[0] != L'\0') {
        return TrimTrailingSlashes(buf);
    }
    Wh_Log(L"[Bootstrap] Wh_GetModStoragePath failed, refusing to fall back outside Windhawk storage");
    return {};
}

bool CreateDirectoryRecursive(const std::wstring& dir) {
    if (dir.empty()) {
        return false;
    }
    std::wstring clean = TrimTrailingSlashes(dir);
    DWORD attr = GetFileAttributesW(clean.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        return true;
    }
    size_t pos = clean.find_last_of(L"\\/");
    if (pos != std::wstring::npos && pos > 2) {
        CreateDirectoryRecursive(clean.substr(0, pos));
    }
    return CreateDirectoryW(clean.c_str(), nullptr) != FALSE || GetLastError() == ERROR_ALREADY_EXISTS;
}

void DeleteDirectoryRecursive(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            std::wstring child = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirectoryRecursive(child);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    RemoveDirectoryW(dir.c_str());
}

bool MoveDirectoryContents(const std::wstring& srcDir, const std::wstring& dstDir) {
    if (!CreateDirectoryRecursive(dstDir)) {
        return false;
    }
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((srcDir + L"\\*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool allOk = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        std::wstring src = srcDir + L"\\" + fd.cFileName;
        std::wstring dst = dstDir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) {
                if (!MoveDirectoryContents(src, dst)) {
                    allOk = false;
                }
            }
        } else {
            if (!MoveFileExW(src.c_str(), dst.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
                if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
                    allOk = false;
                }
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return allOk;
}

bool WriteUtf8File(const std::wstring& path, const char* utf8Text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD len = static_cast<DWORD>(strlen(utf8Text));
    DWORD written = 0;
    BOOL ok = WriteFile(h, utf8Text, len, &written, nullptr);
    CloseHandle(h);
    return ok && written == len;
}

bool DownloadUrlToFile(const std::wstring& url, const std::wstring& destPath) {
    Wh_Log(L"[Bootstrap] Downloading %s", url.c_str());
    WH_GET_URL_CONTENT_OPTIONS opts{};
    opts.optionsSize = sizeof(opts);
    opts.targetFilePath = destPath.c_str();

    const WH_URL_CONTENT* content = Wh_GetUrlContent(url.c_str(), &opts);
    if (!content) {
        Wh_Log(L"[Bootstrap] Wh_GetUrlContent returned null for %s", url.c_str());
        return false;
    }
    int status = content->statusCode;
    Wh_FreeUrlContent(content);
    if (status < 200 || status >= 300) {
        Wh_Log(L"[Bootstrap] HTTP %d for %s", status, url.c_str());
        DeleteFileW(destPath.c_str());
        return false;
    }
    return FileExists(destPath);
}

bool ExtractArchiveWithTar(const std::wstring& archivePath, const std::wstring& destDir) {
    if (!CreateDirectoryRecursive(destDir)) {
        return false;
    }
    wchar_t sysDir[MAX_PATH] = {};
    UINT sysLen = GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir));
    std::wstring tarPath = (sysLen > 0 && sysLen < ARRAYSIZE(sysDir))
                               ? (std::wstring(sysDir) + L"\\tar.exe")
                               : L"C:\\Windows\\System32\\tar.exe";

    std::wstring cmdLine = L"\"" + tarPath + L"\" -xf \"" + archivePath + L"\" -C \"" + destDir + L"\"";
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(tarPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        Wh_Log(L"[Bootstrap] CreateProcessW(tar.exe) failed err=%lu", GetLastError());
        return false;
    }

    HANDLE waits[2] = {pi.hProcess, g_stopEvent};
    DWORD waitCount = g_stopEvent ? 2 : 1;
    DWORD wr = WaitForMultipleObjects(waitCount, waits, FALSE, 180000);
    DWORD exitCode = 1;
    if (wr == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCode != 0) {
        Wh_Log(L"[Bootstrap] tar.exe exited with code=%lu for '%s'", exitCode, archivePath.c_str());
    }
    return exitCode == 0;
}

void StripLuaFilesRecursive(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        std::wstring child = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (_wcsicmp(fd.cFileName, L"lua") == 0) {
                DeleteDirectoryRecursive(child);
            } else {
                StripLuaFilesRecursive(child);
            }
        } else {
            size_t len = wcslen(fd.cFileName);
            if (len >= 4 && _wcsicmp(fd.cFileName + len - 4, L".lua") == 0) {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

bool EnsureRuntimeBootstrapped(const BridgeSettings& cfg, bool& didBootstrap) {
    didBootstrap = false;
#ifdef _WIN64
    constexpr wchar_t kArchDir[] = L"x64";
#else
    constexpr wchar_t kArchDir[] = L"x86";
#endif
    std::wstring binArchDir = cfg.storageDir + L"\\bin\\" + kArchDir;
    std::wstring dllPath = binArchDir + L"\\rime.dll";
    bool needDll = !FileExists(dllPath) || !VerifyFileSha256(dllPath, kLibrimeDllSha256);
    bool needData = cfg.useDefaultDataDir && !FileExists(cfg.userDataDir + L"\\default.yaml");

    if (!needDll && !needData) {
        return true;
    }

    didBootstrap = true;
    ShowToast(
        L10n(L"ms-pinyin-rime Initial Setup", L"ms-pinyin-rime 首次初始化"),
        L10n(L"Downloading librime engine and rime-ice dictionary. Native Microsoft Pinyin remains usable during setup...",
             L"正在下载 librime 引擎与雾凇词库，完成后自动接管输入..."),
        false);

    std::wstring tempRoot = cfg.userStorageDir + L"\\_tmp_" + std::to_wstring(GetTickCount64());
    CreateDirectoryRecursive(tempRoot);

    bool ok = true;

    if (needDll && !g_stopRequested.load(std::memory_order_acquire)) {
        std::wstring url = std::wstring(L"https://github.com/rime/librime/releases/download/") +
                           kLibrimeVersion + L"/rime-" + kLibrimeVersion +
                           L"-Windows-msvc-" + kArchDir + L".7z";
        std::wstring archive = tempRoot + L"\\librime.7z";
        std::wstring extractDir = tempRoot + L"\\librime";
        if (!DownloadUrlToFile(url, archive) ||
            !VerifyFileSha256(archive, kLibrimeArchiveSha256) ||
            !ExtractArchiveWithTar(archive, extractDir)) {
            ShowErrorToast(
                L10n(L"librime Download Failed", L"librime 下载失败"),
                L10n(L"Failed to download or verify librime. Check your network connection or place verified rime.dll in: ",
                     L"下载或校验 librime 失败，请检查网络连接，或手动将 rime.dll 放入：") + binArchDir);
            ok = false;
        } else {
            CreateDirectoryRecursive(binArchDir);
            std::wstring srcDll = extractDir + L"\\dist\\lib\\rime.dll";
            if (!VerifyFileSha256(srcDll, kLibrimeDllSha256) ||
                !CopyFileW(srcDll.c_str(), dllPath.c_str(), FALSE)) {
                Wh_Log(L"[Bootstrap] Failed to verify or copy '%s' -> '%s' err=%lu",
                       srcDll.c_str(), dllPath.c_str(), GetLastError());
                ShowErrorToast(
                    L10n(L"librime Install Failed", L"librime 安装失败"),
                    L10n(L"Failed to verify or write ", L"无法校验或写入 ") + dllPath);
                ok = false;
            }
        }
    }

    if (ok && needData && !g_stopRequested.load(std::memory_order_acquire)) {
        std::wstring url = std::wstring(L"https://github.com/iDvel/rime-ice/archive/") +
                           kPinnedRimeIceCommit + L".zip";
        std::wstring archive = tempRoot + L"\\rime-ice.zip";
        std::wstring extractDir = tempRoot + L"\\rime-ice";
        if (!DownloadUrlToFile(url, archive) ||
            !VerifyFileSha256(archive, kPinnedRimeIceZipSha256) ||
            !ExtractArchiveWithTar(archive, extractDir)) {
            ShowErrorToast(
                L10n(L"rime-ice Download Failed", L"雾凇词库下载失败"),
                L10n(L"Failed to download or verify rime-ice. Check your network connection or place rime-ice in: ",
                     L"下载或校验雾凇词库失败，请检查网络连接，或手动将 rime-ice 放入：") + cfg.userDataDir);
            ok = false;
        } else {
            std::wstring innerDir = FindSingleExtractedSubdir(extractDir);
            if (innerDir.empty() || !ValidateRimeIceExtractedDir(innerDir) ||
                !MoveDirectoryContents(innerDir, cfg.userDataDir)) {
                ShowErrorToast(
                    L10n(L"rime-ice Extract Failed", L"雾凇词库解压失败"),
                    L10n(L"Unable to write to directory: ", L"无法写入目录：") + cfg.userDataDir);
                ok = false;
            } else {
                Wh_SetStringValue(GetRimeIceCommitValueName(cfg.userSid).c_str(), kPinnedRimeIceCommit);
                // Download pinned OpenCC s2t dictionaries for Simplified/Traditional sync
                std::wstring openccDir = cfg.userDataDir + L"\\opencc";
                CreateDirectoryRecursive(openccDir);
                struct OpenCcFileSpec {
                    const wchar_t* name;
                    const char* sha256;
                };
                const OpenCcFileSpec s2tFiles[] = {
                    {L"STPhrases.txt", kOpenCcSTPhrasesSha256},
                    {L"STCharacters.txt", kOpenCcSTCharactersSha256},
                };
                for (const auto& f : s2tFiles) {
                    std::wstring dst = openccDir + L"\\" + f.name;
                    if (!FileExists(dst) || !VerifyFileSha256(dst, f.sha256)) {
                        std::wstring s2tUrl =
                            std::wstring(L"https://raw.githubusercontent.com/BYVoid/OpenCC/") +
                            kPinnedOpenCcCommit + L"/data/dictionary/" + f.name;
                        if (!DownloadUrlToFile(s2tUrl, dst) || !VerifyFileSha256(dst, f.sha256)) {
                            DeleteFileW(dst.c_str());
                            Wh_Log(L"[Bootstrap] OpenCC file verification failed: %s", f.name);
                        }
                    }
                }
                std::wstring s2tJsonPath = openccDir + L"\\s2t.json";
                if (!FileExists(s2tJsonPath)) {
                    static constexpr char kS2tJson[] =
                        "{\n"
                        "  \"name\": \"Simplified Chinese to Traditional Chinese\",\n"
                        "  \"segmentation\": { \"type\": \"mmseg\", \"dict\": { \"type\": \"text\", \"file\": \"STPhrases.txt\" } },\n"
                        "  \"conversion_chain\": [{ \"dict\": { \"type\": \"group\", \"dicts\": [\n"
                        "    { \"type\": \"text\", \"file\": \"STPhrases.txt\" },\n"
                        "    { \"type\": \"text\", \"file\": \"STCharacters.txt\" }\n"
                        "  ] } }]\n"
                        "}\n";
                    WriteUtf8File(s2tJsonPath, kS2tJson);
                }

                // Write minimal default.custom.yaml only if absent (avoid Shift/F4 conflict with MS Pinyin)
                std::wstring defaultCustomPath = cfg.userDataDir + L"\\default.custom.yaml";
                if (!FileExists(defaultCustomPath)) {
                    static constexpr char kDefaultCustom[] =
                        "patch:\n"
                        "  schema_list:\n"
                        "    - schema: rime_ice\n"
                        "  switcher/hotkeys: []\n"
                        "  ascii_composer/switch_key/Shift_L: noop\n"
                        "  ascii_composer/switch_key/Shift_R: noop\n"
                        "  ascii_composer/switch_key/Control_L: noop\n"
                        "  ascii_composer/switch_key/Control_R: noop\n";
                    WriteUtf8File(defaultCustomPath, kDefaultCustom);
                }
            }
        }
    }

    DeleteDirectoryRecursive(tempRoot);
    return ok && !g_stopRequested.load(std::memory_order_acquire);
}

void RimeNotificationCallback(void* /*context_object*/,
                              RimeSessionId sessionId,
                              const char* messageType,
                              const char* messageValue) {
    Wh_Log(L"[Rime][Notify] sid=%llu type=%s value=%s",
           static_cast<unsigned long long>(sessionId),
           Utf8ToWide(messageType).c_str(),
           Utf8ToWide(messageValue).c_str());
    if (messageType && messageValue &&
        strcmp(messageType, "deploy") == 0 &&
        strcmp(messageValue, "failure") == 0) {
        g_deployFailed.store(true, std::memory_order_release);
    }
}

BridgeSettings ReadBridgeSettings() {
    BridgeSettings s;
    s.storageDir = GetModStorageDir();
    s.userSid = GetCurrentUserSidString();
    if (!s.storageDir.empty() && !s.userSid.empty()) {
        s.userStorageDir = s.storageDir + L"\\users\\" + s.userSid;
        s.stagingDir = s.userStorageDir + L"\\build";
        s.logDir = s.userStorageDir + L"\\logs";
    }

    auto rawUserDir = WindhawkUtils::StringSetting::make(L"userDataDir");
    if (*rawUserDir.get()) {
        s.userDataDir = ExpandEnvPath(rawUserDir.get());
        s.useDefaultDataDir = false;
    } else if (!s.userStorageDir.empty()) {
        s.userDataDir = s.userStorageDir + L"\\data";
        s.useDefaultDataDir = true;
    }

    auto rawSharedDir = WindhawkUtils::StringSetting::make(L"sharedDataDir");
    if (*rawSharedDir.get()) {
        s.sharedDataDir = ExpandEnvPath(rawSharedDir.get());
    } else {
        s.sharedDataDir = s.userDataDir;
    }

    auto rawSchema = WindhawkUtils::StringSetting::make(L"schemaId");
    if (*rawSchema.get()) {
        s.schemaId = WideToUtf8(rawSchema.get());
    } else {
        s.schemaId = "rime_ice";
    }

    s.autoUpdateRimeIce = Wh_GetIntSetting(L"autoUpdateRimeIce") != 0;
    s.logVerbose = Wh_GetIntSetting(L"logVerbose") != 0;
    return s;
}

bool InitRimeEngineLocked(const BridgeSettings& cfg, bool fullDeploy) {
    g_rimeReady.store(false, std::memory_order_release);
    if (cfg.storageDir.empty() || cfg.userStorageDir.empty() || cfg.userDataDir.empty()) {
        Wh_Log(L"[Rime] Storage path or user SID unavailable, aborting initialization");
        return false;
    }

    bool didBootstrap = false;
    if (!EnsureRuntimeBootstrapped(cfg, didBootstrap)) {
        return false;
    }

#ifdef _WIN64
    constexpr wchar_t kArchDir[] = L"x64";
#else
    constexpr wchar_t kArchDir[] = L"x86";
#endif
    std::wstring binDir = cfg.storageDir + L"\\bin\\" + kArchDir;
    std::wstring dllPath = binDir + L"\\rime.dll";

    CreateDirectoryRecursive(cfg.logDir);
    CreateDirectoryRecursive(cfg.stagingDir);
    CreateDirectoryRecursive(cfg.userDataDir);

    if (!g_hRimeDll) {
        // Hold a read-only shared handle across hash verification and LoadLibraryW to prevent TOCTOU.
        HANDLE hDllFile = CreateFileW(dllPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hDllFile == INVALID_HANDLE_VALUE ||
            !VerifyFileHandleSha256(hDllFile, dllPath, kLibrimeDllSha256)) {
            if (hDllFile != INVALID_HANDLE_VALUE) {
                CloseHandle(hDllFile);
            }
            Wh_Log(L"[Rime] Refusing to load unverified rime.dll: '%s'", dllPath.c_str());
            ShowErrorToast(
                L10n(L"ms-pinyin-rime Startup Failed", L"ms-pinyin-rime 启动失败"),
                L10n(L"SHA-256 verification failed for rime.dll: ", L"rime.dll 的 SHA-256 校验失败：") + dllPath);
            return false;
        }
        SetDllDirectoryW(binDir.c_str());
        g_hRimeDll = LoadLibraryW(dllPath.c_str());
        DWORD loadErr = GetLastError();
        SetDllDirectoryW(nullptr);
        CloseHandle(hDllFile);
        if (!g_hRimeDll) {
            Wh_Log(L"[Rime] LoadLibraryW failed (%s): '%s' err=%lu",
                   kArchDir, dllPath.c_str(), loadErr);
            ShowErrorToast(
                L10n(L"ms-pinyin-rime Startup Failed", L"ms-pinyin-rime 启动失败"),
                L10n(L"Failed to load rime.dll (err=", L"无法加载 rime.dll (err=") +
                    std::to_wstring(loadErr) + L"), dir: " + binDir);
            return false;
        }
        using RimeGetApi_t = RimeApi* (*)();
        auto getApi = reinterpret_cast<RimeGetApi_t>(GetProcAddress(g_hRimeDll, "rime_get_api"));
        if (!getApi) {
            DWORD err = GetLastError();
            Wh_Log(L"[Rime] GetProcAddress(rime_get_api) failed err=%lu", err);
            ShowErrorToast(
                L10n(L"ms-pinyin-rime Startup Failed", L"ms-pinyin-rime 启动失败"),
                L10n(L"rime.dll is missing the rime_get_api export.", L"rime.dll 缺少 rime_get_api 导出，请检查运行时版本。"));
            return false;
        }
        g_rimeApi = getApi();
        if (!g_rimeApi) {
            Wh_Log(L"[Rime] rime_get_api() returned null");
            ShowErrorToast(
                L10n(L"ms-pinyin-rime Startup Failed", L"ms-pinyin-rime 启动失败"),
                L10n(L"rime_get_api() returned null.", L"rime_get_api() 返回空指针，请检查 rime.dll。"));
            return false;
        }
        Wh_Log(L"[Rime] Loaded (%s) '%s' version=%s",
               kArchDir,
               dllPath.c_str(),
               Utf8ToWide(g_rimeApi->get_version ? g_rimeApi->get_version() : "unknown").c_str());
    }

    if (g_sessionId && g_rimeApi->destroy_session) {
        g_rimeApi->destroy_session(g_sessionId);
        g_sessionId = 0;
    }
    if (g_setupCalled && g_rimeApi->finalize) {
        g_rimeApi->finalize();
    }

    g_sharedDataDirUtf8 = WideToUtf8(cfg.sharedDataDir);
    g_userDataDirUtf8 = WideToUtf8(cfg.userDataDir);
    g_stagingDirUtf8 = WideToUtf8(cfg.stagingDir);
    g_logDirUtf8 = WideToUtf8(cfg.logDir);
    std::wstring errorLogPath = cfg.logDir + L"\\rime.ms-pinyin-rime.ERROR";
    uint64_t errLogBefore = g_setupCalled ? GetFileSizeU64(errorLogPath) : 0;

    RIME_STRUCT(RimeTraits, traits);
    traits.shared_data_dir = g_sharedDataDirUtf8.c_str();
    traits.user_data_dir = g_userDataDirUtf8.c_str();
    traits.staging_dir = g_stagingDirUtf8.c_str();
    traits.log_dir = g_logDirUtf8.c_str();
    traits.distribution_name = "ms-pinyin-rime";
    traits.distribution_code_name = "ms-pinyin-rime";
    traits.distribution_version = "0.1.0";
    traits.app_name = "rime.ms-pinyin-rime";

    if (!g_setupCalled) {
        g_rimeApi->setup(&traits);
        g_setupCalled = true;
    }
    if (g_rimeApi->set_notification_handler) {
        g_rimeApi->set_notification_handler(RimeNotificationCallback, nullptr);
    }

    g_rimeApi->initialize(&traits);
    if (g_rimeApi->start_maintenance) {
        g_deployFailed.store(false, std::memory_order_release);
        Wh_Log(L"[Rime] Starting %s maintenance/deploy...", fullDeploy ? L"full" : L"incremental");
        g_rimeApi->start_maintenance(fullDeploy ? 1 : 0);
        if (g_rimeApi->join_maintenance_thread) {
            g_rimeApi->join_maintenance_thread();
        }
        Wh_Log(L"[Rime] Maintenance/deploy finished (deployFailed=%d).",
               g_deployFailed.load(std::memory_order_acquire) ? 1 : 0);
    }

    if (g_desiredPageSize >= 1 && g_desiredPageSize <= 10) {
        if (PatchBuiltSchemaPageSize(cfg, g_desiredPageSize)) {
            g_appliedPageSize = g_desiredPageSize;
        }
    }

    if (!RecreateSessionLocked(cfg)) {
        ShowErrorToast(
            L10n(L"ms-pinyin-rime Startup Failed", L"ms-pinyin-rime 启动失败"),
            L10n(L"Failed to create Rime session. See logs: ", L"无法创建 Rime 会话，请查看日志：") + cfg.logDir);
        return false;
    }

    uint64_t errLogAfter = GetFileSizeU64(errorLogPath);
    bool hadErrorLog = (errLogAfter > errLogBefore);
    if (g_deployFailed.load(std::memory_order_acquire) || hadErrorLog) {
        std::wstring summary = hadErrorLog ? ReadFirstErrorLineFromOffset(errorLogPath, errLogBefore) : L"";
        if (summary.empty()) {
            summary = L10n(L"Check your YAML config or see log: ", L"请检查 YAML 配置或查看日志：") + errorLogPath;
        }
        Wh_Log(L"[Rime] Detected init/deploy error (deployFailed=%d errBytes=%llu->%llu): %s",
               g_deployFailed.load(std::memory_order_acquire) ? 1 : 0,
               static_cast<unsigned long long>(errLogBefore),
               static_cast<unsigned long long>(errLogAfter),
               summary.c_str());
        ShowErrorToast(L10n(L"Rime Config Load Error", L"Rime 配置加载出错"), summary);
    } else if (didBootstrap) {
        ShowToast(
            L10n(L"ms-pinyin-rime Ready", L"ms-pinyin-rime 已就绪"),
            L10n(L"librime engine and rime-ice dictionary are ready to use.",
                 L"librime 引擎与雾凇词库部署完成，现在可以直接输入。"),
            false);
    }

    g_rimeReady.store(true, std::memory_order_release);
    Wh_Log(L"[Rime] Engine ready (sid=%llu userData='%s' sharedData='%s' staging='%s')",
           static_cast<unsigned long long>(g_sessionId),
           cfg.userDataDir.c_str(),
           cfg.sharedDataDir.c_str(),
           cfg.stagingDir.c_str());
    return true;
}

void ShutdownRimeEngineLocked() {
    g_rimeReady.store(false, std::memory_order_release);
    if (g_rimeApi) {
        if (g_sessionId && g_rimeApi->destroy_session) {
            g_rimeApi->destroy_session(g_sessionId);
            g_sessionId = 0;
        }
        if (g_setupCalled && g_rimeApi->finalize) {
            g_rimeApi->finalize();
        }
    }
}

void AppendBytes(std::vector<uint8_t>& buf, const void* data, size_t len) {
    if (len == 0) {
        return;
    }
    const auto* p = reinterpret_cast<const uint8_t*>(data);
    buf.insert(buf.end(), p, p + len);
}

std::string ExtractUtf8EdgeChar(const std::string& s, bool last) {
    if (s.empty()) {
        return {};
    }
    if (!last) {
        size_t len = 1;
        while (len < s.size() && (static_cast<unsigned char>(s[len]) & 0xC0u) == 0x80u) {
            ++len;
        }
        return s.substr(0, len);
    }
    size_t pos = s.size() - 1;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
        --pos;
    }
    return s.substr(pos);
}

std::vector<uint8_t> BuildStateResponseLocked(
    bool handled,
    bool includeCandidates = true,
    const std::string& overrideCommit = {}) {
    std::string commitText = overrideCommit;
    std::string preeditText;
    struct CandEntry {
        std::string text;
        std::string comment;
    };
    std::vector<CandEntry> cands;

    BridgeResponseHeader hdr{};
    hdr.magic = kProtoMagic;
    hdr.version = kProtoVersion;
    hdr.flags = (handled ? static_cast<uint32_t>(kRespHandled) : 0u) |
                (g_rimeReady.load(std::memory_order_relaxed) ? static_cast<uint32_t>(kRespReady) : 0u);

    if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
        RIME_STRUCT(RimeCommit, commit);
        if (g_rimeApi->get_commit(g_sessionId, &commit)) {
            if (commit.text && commitText.empty()) {
                commitText = commit.text;
            }
            g_rimeApi->free_commit(&commit);
        }

        RIME_STRUCT(RimeContext, ctx);
        if (g_rimeApi->get_context(g_sessionId, &ctx)) {
            if (ctx.composition.preedit) {
                preeditText = ctx.composition.preedit;
            }
            if (preeditText != g_lastPreeditUtf8) {
                g_lastPreeditUtf8 = preeditText;
                g_candFetchLimit = kDefaultCandFetchLimit;
            }

            hdr.caretPos = ctx.composition.cursor_pos;
            hdr.pageNo = ctx.menu.page_no;
            hdr.pageSize = ctx.menu.page_size;
            int safePageSize = (ctx.menu.page_size > 0) ? ctx.menu.page_size : 5;
            int safePageNo = (ctx.menu.page_no >= 0) ? ctx.menu.page_no : 0;
            int safeHi = (ctx.menu.highlighted_candidate_index >= 0) ? ctx.menu.highlighted_candidate_index : 0;
            hdr.highlighted = safePageNo * safePageSize + safeHi;

            if (includeCandidates && ctx.menu.num_candidates > 0) {
                if (g_rimeApi->candidate_list_begin &&
                    g_rimeApi->candidate_list_next &&
                    g_rimeApi->candidate_list_end) {
                    int minNeeded = (safePageNo + 3) * safePageSize;
                    int fetchLimit = (g_candFetchLimit > minNeeded) ? g_candFetchLimit : minNeeded;
                    if (fetchLimit > kMaxCandFetchLimit) {
                        fetchLimit = kMaxCandFetchLimit;
                    }
                    g_candFetchLimit = fetchLimit;

                    RimeCandidateListIterator iter{};
                    bool hasMore = false;
                    if (g_rimeApi->candidate_list_begin(g_sessionId, &iter)) {
                        cands.reserve(static_cast<size_t>(fetchLimit));
                        while (static_cast<int>(cands.size()) < fetchLimit &&
                               g_rimeApi->candidate_list_next(&iter)) {
                            CandEntry e;
                            if (iter.candidate.text) {
                                e.text = iter.candidate.text;
                            }
                            if (iter.candidate.comment) {
                                e.comment = iter.candidate.comment;
                            }
                            cands.push_back(std::move(e));
                        }
                        if (static_cast<int>(cands.size()) >= fetchLimit &&
                            g_rimeApi->candidate_list_next(&iter)) {
                            hasMore = true;
                        }
                        g_rimeApi->candidate_list_end(&iter);
                    }
                    if (!hasMore) {
                        hdr.flags |= kRespLastPage;
                    }
                } else if (ctx.menu.candidates) {
                    int count = ctx.menu.num_candidates;
                    cands.reserve(static_cast<size_t>(count));
                    for (int i = 0; i < count; ++i) {
                        CandEntry e;
                        if (ctx.menu.candidates[i].text) {
                            e.text = ctx.menu.candidates[i].text;
                        }
                        if (ctx.menu.candidates[i].comment) {
                            e.comment = ctx.menu.candidates[i].comment;
                        }
                        cands.push_back(std::move(e));
                    }
                    if (ctx.menu.is_last_page) {
                        hdr.flags |= kRespLastPage;
                    }
                }
            } else if (ctx.menu.is_last_page) {
                hdr.flags |= kRespLastPage;
            }
            g_rimeApi->free_context(&ctx);
        }

        RIME_STRUCT(RimeStatus, status);
        if (g_rimeApi->get_status(g_sessionId, &status)) {
            if (status.is_composing) {
                hdr.flags |= kRespComposing;
            }
            g_rimeApi->free_status(&status);
        }
    }

    hdr.candCount = static_cast<uint32_t>(cands.size());
    hdr.commitBytes = static_cast<uint32_t>(commitText.size());
    hdr.preeditBytes = static_cast<uint32_t>(preeditText.size());

    std::vector<uint8_t> body;
    body.reserve(sizeof(hdr) + commitText.size() + preeditText.size() + cands.size() * 24);
    AppendBytes(body, &hdr, sizeof(hdr));
    AppendBytes(body, commitText.data(), commitText.size());
    AppendBytes(body, preeditText.data(), preeditText.size());
    for (const auto& c : cands) {
        BridgeCandHeader ch{
            static_cast<uint32_t>(c.text.size()),
            static_cast<uint32_t>(c.comment.size()),
        };
        AppendBytes(body, &ch, sizeof(ch));
        AppendBytes(body, c.text.data(), c.text.size());
        AppendBytes(body, c.comment.data(), c.comment.size());
    }

    // Prepend 4-byte total body length
    std::vector<uint8_t> frame;
    frame.reserve(sizeof(uint32_t) + body.size());
    uint32_t totalLen = static_cast<uint32_t>(body.size());
    AppendBytes(frame, &totalLen, sizeof(totalLen));
    AppendBytes(frame, body.data(), body.size());
    return frame;
}

std::vector<uint8_t> HandleBridgeRequest(const BridgeRequest& req) {
    AcquireSRWLockExclusive(&g_rimeLock);

    bool handled = false;
    bool includeCandidates = true;
    std::string overrideCommit;
    if (req.magic == kProtoMagic && req.version == kProtoVersion) {
        switch (static_cast<ReqOp>(req.op)) {
            case ReqOp::Key:
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
                    handled = g_rimeApi->process_key(
                                  g_sessionId,
                                  static_cast<int>(req.arg1),
                                  static_cast<int>(req.arg2)) != 0;
                    if (g_logVerbose.load(std::memory_order_relaxed)) {
                        Wh_Log(L"[Bridge][Key] vk=0x%02X keysym=0x%X mask=0x%X -> handled=%d",
                               req.arg3, req.arg1, req.arg2, handled ? 1 : 0);
                    }
                }
                break;

            case ReqOp::Select:
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
                    if (g_rimeApi->select_candidate) {
                        handled = g_rimeApi->select_candidate(
                                      g_sessionId, static_cast<size_t>(req.arg1)) != 0;
                    } else if (g_rimeApi->select_candidate_on_current_page) {
                        handled = g_rimeApi->select_candidate_on_current_page(
                                      g_sessionId, static_cast<size_t>(req.arg1)) != 0;
                    }
                    if (g_logVerbose.load(std::memory_order_relaxed)) {
                        Wh_Log(L"[Bridge][Select] globalIndex=%u -> handled=%d",
                               req.arg1, handled ? 1 : 0);
                    }
                }
                break;

            case ReqOp::Clear:
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
                    g_rimeApi->clear_composition(g_sessionId);
                    g_lastPreeditUtf8.clear();
                    g_candFetchLimit = kDefaultCandFetchLimit;
                    handled = true;
                    includeCandidates = false;
                    if (g_logVerbose.load(std::memory_order_relaxed)) {
                        Wh_Log(L"[Bridge][Clear]");
                    }
                }
                break;

            case ReqOp::SetPageSize: {
                int nextSize = static_cast<int>(req.arg1);
                if (nextSize < 1) {
                    nextSize = 1;
                } else if (nextSize > 10) {
                    nextSize = 10;
                }
                g_desiredPageSize = nextSize;
                includeCandidates = false;
                if (g_rimeApi && g_rimeReady.load(std::memory_order_relaxed)) {
                    if (g_appliedPageSize == nextSize) {
                        handled = true;
                    } else if (PatchBuiltSchemaPageSize(g_settings, nextSize) &&
                               RecreateSessionLocked(g_settings)) {
                        g_appliedPageSize = nextSize;
                        handled = true;
                        Wh_Log(L"[Bridge][SetPageSize] applied page_size=%d", nextSize);
                    }
                }
                break;
            }

            case ReqOp::Highlight:
                includeCandidates = false;
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed) &&
                    g_rimeApi->highlight_candidate) {
                    handled = g_rimeApi->highlight_candidate(
                                  g_sessionId, static_cast<size_t>(req.arg1)) != 0;
                    if (g_logVerbose.load(std::memory_order_relaxed)) {
                        Wh_Log(L"[Bridge][Highlight] globalIndex=%u -> handled=%d",
                               req.arg1, handled ? 1 : 0);
                    }
                }
                break;

            case ReqOp::LoadMore:
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
                    int reqMin = static_cast<int>(req.arg1);
                    int nextLimit = g_candFetchLimit + kDefaultCandFetchLimit;
                    if (reqMin > nextLimit) {
                        nextLimit = reqMin;
                    }
                    if (nextLimit > kMaxCandFetchLimit) {
                        nextLimit = kMaxCandFetchLimit;
                    }
                    g_candFetchLimit = nextLimit;
                    handled = true;
                    if (g_logVerbose.load(std::memory_order_relaxed)) {
                        Wh_Log(L"[Bridge][LoadMore] limit=%d", g_candFetchLimit);
                    }
                }
                break;

            case ReqOp::SyncOptions: {
                includeCandidates = false;
                uint32_t validMask = req.arg1;
                uint32_t valueMask = req.arg2;
                g_syncedOptValidMask |= validMask;
                g_syncedOptValueMask = (g_syncedOptValueMask & ~validMask) | (valueMask & validMask);
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
                    ApplySyncedOptionsLocked();
                    handled = true;
                    Wh_Log(L"[Bridge][SyncOptions] valid=0x%X value=0x%X (trad=%d ascii_punct=%d full_shape=%d)",
                           validMask, valueMask,
                           (g_syncedOptValueMask & kOptTraditional) ? 1 : 0,
                           (g_syncedOptValueMask & kOptAsciiPunct) ? 1 : 0,
                           (g_syncedOptValueMask & kOptFullShape) ? 1 : 0);
                }
                break;
            }

            case ReqOp::ChangePage:
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed) &&
                    g_rimeApi->change_page) {
                    Bool moved = g_rimeApi->change_page(g_sessionId, req.arg1 != 0 ? 1 : 0);
                    handled = true;
                    if (g_logVerbose.load(std::memory_order_relaxed)) {
                        Wh_Log(L"[Bridge][ChangePage] backward=%u -> moved=%d", req.arg1, moved);
                    }
                }
                break;

            case ReqOp::SelectChar:
                if (g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
                    RIME_STRUCT(RimeContext, ctx);
                    std::string selectedCand;
                    std::string commitPreview;
                    if (g_rimeApi->get_context(g_sessionId, &ctx)) {
                        if (ctx.menu.num_candidates > 0 && ctx.menu.candidates) {
                            int hi = ctx.menu.highlighted_candidate_index;
                            if (hi < 0 || hi >= ctx.menu.num_candidates) {
                                hi = 0;
                            }
                            if (ctx.menu.candidates[hi].text) {
                                selectedCand = ctx.menu.candidates[hi].text;
                            }
                        }
                        if (ctx.commit_text_preview) {
                            commitPreview = ctx.commit_text_preview;
                        }
                        g_rimeApi->free_context(&ctx);
                    }

                    if (!selectedCand.empty()) {
                        std::string selectedChar = ExtractUtf8EdgeChar(selectedCand, req.arg1 != 0);
                        std::string rawInput;
                        if (g_rimeApi->get_input) {
                            const char* inp = g_rimeApi->get_input(g_sessionId);
                            if (inp) {
                                rawInput = inp;
                            }
                        }
                        size_t caretPos = g_rimeApi->get_caret_pos ? g_rimeApi->get_caret_pos(g_sessionId) : rawInput.size();
                        if (caretPos > rawInput.size()) {
                            caretPos = rawInput.size();
                        }

                        std::string part2;
                        size_t pos = commitPreview.find(selectedCand);
                        if (pos != std::string::npos) {
                            overrideCommit = commitPreview.substr(0, pos) + selectedChar;
                            part2 = commitPreview.substr(pos + selectedCand.size());
                            if (caretPos < rawInput.size()) {
                                part2 += rawInput.substr(caretPos);
                            }
                        } else {
                            overrideCommit = selectedChar;
                        }

                        g_rimeApi->clear_composition(g_sessionId);
                        g_lastPreeditUtf8.clear();
                        g_candFetchLimit = kDefaultCandFetchLimit;
                        if (!part2.empty() && g_rimeApi->set_input) {
                            g_rimeApi->set_input(g_sessionId, part2.c_str());
                        }
                        handled = true;
                        if (g_logVerbose.load(std::memory_order_relaxed)) {
                            Wh_Log(L"[Bridge][SelectChar] last=%u commit='%s' rem='%s'",
                                   req.arg1,
                                   Utf8ToWide(overrideCommit.c_str()).c_str(),
                                   Utf8ToWide(part2.c_str()).c_str());
                        }
                    }
                }
                break;
        }
    }

    std::vector<uint8_t> resp = BuildStateResponseLocked(handled, includeCandidates, overrideCommit);
    ReleaseSRWLockExclusive(&g_rimeLock);
    return resp;
}

// =============================================================================
// Overlapped Named Pipe I/O Helpers
// =============================================================================

bool ReadExactOverlapped(HANDLE hPipe, void* dst, DWORD len, HANDLE hIoEvent) {
    auto* ptr = reinterpret_cast<uint8_t*>(dst);
    DWORD total = 0;
    while (total < len) {
        if (g_stopRequested.load(std::memory_order_acquire)) {
            return false;
        }
        ResetEvent(hIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = hIoEvent;
        DWORD got = 0;
        BOOL ok = ReadFile(hPipe, ptr + total, len - total, &got, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {hIoEvent, g_stopEvent};
                DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wr != WAIT_OBJECT_0) {
                    CancelIoEx(hPipe, &ov);
                    DWORD cancelled = 0;
                    GetOverlappedResult(hPipe, &ov, &cancelled, TRUE);
                    return false;
                }
                if (!GetOverlappedResult(hPipe, &ov, &got, FALSE)) {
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

bool WriteExactOverlapped(HANDLE hPipe, const void* src, DWORD len, HANDLE hIoEvent) {
    const auto* ptr = reinterpret_cast<const uint8_t*>(src);
    DWORD total = 0;
    while (total < len) {
        if (g_stopRequested.load(std::memory_order_acquire)) {
            return false;
        }
        ResetEvent(hIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = hIoEvent;
        DWORD written = 0;
        BOOL ok = WriteFile(hPipe, ptr + total, len - total, &written, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {hIoEvent, g_stopEvent};
                DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (wr != WAIT_OBJECT_0) {
                    CancelIoEx(hPipe, &ov);
                    DWORD cancelled = 0;
                    GetOverlappedResult(hPipe, &ov, &cancelled, TRUE);
                    return false;
                }
                if (!GetOverlappedResult(hPipe, &ov, &written, FALSE)) {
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

HANDLE CreateBridgePipeInstance(const std::wstring& userSid) {
    if (userSid.empty()) {
        return INVALID_HANDLE_VALUE;
    }

    std::wstring sddl = L"D:P(A;;GA;;;" + userSid + L")";
    PSECURITY_DESCRIPTOR pSd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &pSd, nullptr)) {
        Wh_Log(L"[Bridge] Failed to build pipe SDDL err=%lu", GetLastError());
        return INVALID_HANDLE_VALUE;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = pSd;
    sa.bInheritHandle = FALSE;

    std::wstring pipeName = GetBridgePipeName();
    HANDLE hPipe = CreateNamedPipeW(
        pipeName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        65536,
        65536,
        0,
        &sa);

    LocalFree(pSd);
    return hPipe;
}

DWORD WINAPI CheckRimeIceUpdateThreadProc(LPVOID /*param*/) {
    AcquireSRWLockShared(&g_rimeLock);
    BridgeSettings cfg = g_settings;
    ReleaseSRWLockShared(&g_rimeLock);

    if (!cfg.autoUpdateRimeIce || !cfg.useDefaultDataDir ||
        g_stopRequested.load(std::memory_order_acquire)) {
        Wh_Log(L"[Update] Skipped (autoUpdate=%d useDefaultDataDir=%d stop=%d)",
               cfg.autoUpdateRimeIce ? 1 : 0,
               cfg.useDefaultDataDir ? 1 : 0,
               g_stopRequested.load(std::memory_order_acquire) ? 1 : 0);
        return 0;
    }

    Wh_Log(L"[Update] Background dictionary/config update check started");
    std::wstring latestSha = FetchLatestRimeIceCommitSha();
    if (latestSha.empty() || g_stopRequested.load(std::memory_order_acquire)) {
        return 0;
    }

    std::wstring commitKey = GetRimeIceCommitValueName(cfg.userSid);
    wchar_t savedBuf[64] = {};
    Wh_GetStringValue(commitKey.c_str(), savedBuf, ARRAYSIZE(savedBuf));
    if (_wcsicmp(savedBuf, latestSha.c_str()) == 0) {
        Wh_Log(L"[Update] rime-ice already up to date (%.*s)", 7, latestSha.c_str());
        return 0;
    }

    Wh_Log(L"[Update] New rime-ice commit detected: %.*s (local=%s), downloading...",
           7, latestSha.c_str(), savedBuf[0] ? savedBuf : L"none");

    std::wstring tempRoot = cfg.userStorageDir + L"\\_upd_" + std::to_wstring(GetTickCount64());
    CreateDirectoryRecursive(tempRoot);

    std::wstring url = L"https://github.com/iDvel/rime-ice/archive/" + latestSha + L".zip";
    std::wstring archive = tempRoot + L"\\rime-ice.zip";
    std::wstring extractDir = tempRoot + L"\\rime-ice";

    bool ok = DownloadUrlToFile(url, archive) && ExtractArchiveWithTar(archive, extractDir);
    std::wstring innerDir = ok ? FindSingleExtractedSubdir(extractDir) : L"";
    if (!ok || innerDir.empty() || !ValidateRimeIceExtractedDir(innerDir)) {
        Wh_Log(L"[Update] Download or validation failed for commit %.*s, keeping existing data",
               7, latestSha.c_str());
        DeleteDirectoryRecursive(tempRoot);
        return 0;
    }

    if (g_stopRequested.load(std::memory_order_acquire)) {
        DeleteDirectoryRecursive(tempRoot);
        return 0;
    }

    // Only update dictionaries and YAML configs; never overwrite pinned Lua scripts.
    StripLuaFilesRecursive(innerDir);

    // Preserve user custom_phrase.txt if already present
    if (FileExists(cfg.userDataDir + L"\\custom_phrase.txt")) {
        DeleteFileW((innerDir + L"\\custom_phrase.txt").c_str());
    }

    AcquireSRWLockExclusive(&g_rimeLock);
    if (!g_stopRequested.load(std::memory_order_acquire) &&
        g_settings.useDefaultDataDir &&
        g_settings.userDataDir == cfg.userDataDir &&
        g_rimeApi && g_rimeReady.load(std::memory_order_relaxed)) {
        if (MoveDirectoryContents(innerDir, cfg.userDataDir)) {
            std::wstring errorLogPath = cfg.logDir + L"\\rime.ms-pinyin-rime.ERROR";
            uint64_t errBefore = GetFileSizeU64(errorLogPath);
            g_deployFailed.store(false, std::memory_order_release);

            if (g_rimeApi->start_maintenance) {
                g_rimeApi->start_maintenance(0);
                if (g_rimeApi->join_maintenance_thread) {
                    g_rimeApi->join_maintenance_thread();
                }
            }
            if (g_desiredPageSize >= 1 && g_desiredPageSize <= 10) {
                if (PatchBuiltSchemaPageSize(g_settings, g_desiredPageSize)) {
                    g_appliedPageSize = g_desiredPageSize;
                }
            }
            bool sessOk = RecreateSessionLocked(g_settings);
            uint64_t errAfter = GetFileSizeU64(errorLogPath);
            if (sessOk && !g_deployFailed.load(std::memory_order_acquire) && errAfter <= errBefore) {
                Wh_SetStringValue(commitKey.c_str(), latestSha.c_str());
                Wh_Log(L"[Update] rime-ice dictionaries/configs updated and deployed cleanly to %.*s",
                       7, latestSha.c_str());
            } else {
                Wh_Log(L"[Update] rime-ice deploy reported errors for %.*s (sessOk=%d deployFailed=%d err=%llu->%llu)",
                       7, latestSha.c_str(),
                       sessOk ? 1 : 0,
                       g_deployFailed.load(std::memory_order_acquire) ? 1 : 0,
                       static_cast<unsigned long long>(errBefore),
                       static_cast<unsigned long long>(errAfter));
            }
        } else {
            Wh_Log(L"[Update] Failed to apply extracted files into '%s'", cfg.userDataDir.c_str());
        }
    }
    ReleaseSRWLockExclusive(&g_rimeLock);

    DeleteDirectoryRecursive(tempRoot);
    return 0;
}

DWORD WINAPI PipeServerThreadProc(LPVOID /*param*/) {
    Wh_Log(L"[Bridge] Server thread started (PID=%lu)", GetCurrentProcessId());

    // Claim the per-session, user-restricted named pipe immediately before downloading/deploying
    // so no other process can take the pipe name during startup.
    AcquireSRWLockShared(&g_rimeLock);
    std::wstring userSid = g_settings.userSid;
    ReleaseSRWLockShared(&g_rimeLock);

    HANDLE hPipe = CreateBridgePipeInstance(userSid);
    if (hPipe == INVALID_HANDLE_VALUE) {
        Wh_Log(L"[Bridge] CreateNamedPipeW failed err=%lu", GetLastError());
        return 1;
    }

    // Initialize Rime on the worker thread so WhTool_ModInit never blocks Windhawk startup.
    AcquireSRWLockExclusive(&g_rimeLock);
    bool initOk = InitRimeEngineLocked(g_settings, false);
    bool shouldCheckUpdate = initOk && g_settings.autoUpdateRimeIce && g_settings.useDefaultDataDir;
    ReleaseSRWLockExclusive(&g_rimeLock);

    if (shouldCheckUpdate && !g_stopRequested.load(std::memory_order_acquire)) {
        Wh_Log(L"[Update] Spawning background rime-ice update check thread");
        g_updateThread = CreateThread(nullptr, 0, CheckRimeIceUpdateThreadProc, nullptr, 0, nullptr);
    } else if (initOk) {
        Wh_Log(L"[Update] Update check not scheduled (autoUpdate=%d useDefaultDataDir=%d)",
               g_settings.autoUpdateRimeIce ? 1 : 0,
               g_settings.useDefaultDataDir ? 1 : 0);
    }

    HANDLE hIoEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hIoEvent) {
        Wh_Log(L"[Bridge] CreateEventW failed err=%lu", GetLastError());
        CloseHandle(hPipe);
        return 1;
    }

    auto HandlePendingReinit = []() {
        if (g_reinitRequested.exchange(false, std::memory_order_acq_rel)) {
            if (g_reinitEvent) {
                ResetEvent(g_reinitEvent);
            }
            AcquireSRWLockExclusive(&g_rimeLock);
            if (!g_stopRequested.load(std::memory_order_acquire)) {
                Wh_Log(L"[Bridge] Reinitializing Rime on worker thread after settings change");
                InitRimeEngineLocked(g_settings, false);
            }
            ReleaseSRWLockExclusive(&g_rimeLock);
        }
    };

    while (!g_stopRequested.load(std::memory_order_acquire)) {
        HandlePendingReinit();

        ResetEvent(hIoEvent);
        OVERLAPPED ov{};
        ov.hEvent = hIoEvent;
        BOOL connected = ConnectNamedPipe(hPipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[3] = {hIoEvent, g_stopEvent, g_reinitEvent};
                DWORD waitCount = g_reinitEvent ? 3 : 2;
                DWORD wr = WaitForMultipleObjects(waitCount, waits, FALSE, INFINITE);
                if (wr == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(hPipe, &ov, &dummy, FALSE);
                } else if (wr == WAIT_OBJECT_0 + 2) {
                    CancelIoEx(hPipe, &ov);
                    DWORD cancelled = 0;
                    GetOverlappedResult(hPipe, &ov, &cancelled, TRUE);
                    DisconnectNamedPipe(hPipe);
                    HandlePendingReinit();
                    continue;
                } else {
                    CancelIoEx(hPipe, &ov);
                    DWORD cancelled = 0;
                    GetOverlappedResult(hPipe, &ov, &cancelled, TRUE);
                    break;
                }
            } else {
                // e.g. ERROR_NO_DATA when a client connected and timed out during startup/reinit.
                Wh_Log(L"[Bridge] ConnectNamedPipe err=%lu, resetting pipe instance", err);
            }
        }

        if (!connected) {
            DisconnectNamedPipe(hPipe);
            WaitForSingleObject(g_stopEvent, 50);
            continue;
        }

        Wh_Log(L"[Bridge] Client connected");
        while (!g_stopRequested.load(std::memory_order_acquire)) {
            HandlePendingReinit();
            BridgeRequest req{};
            if (!ReadExactOverlapped(hPipe, &req, sizeof(req), hIoEvent)) {
                break;
            }
            std::vector<uint8_t> resp = HandleBridgeRequest(req);
            if (!WriteExactOverlapped(hPipe, resp.data(), static_cast<DWORD>(resp.size()), hIoEvent)) {
                break;
            }
        }
        Wh_Log(L"[Bridge] Client disconnected");
        DisconnectNamedPipe(hPipe);
    }

    CloseHandle(hPipe);
    CloseHandle(hIoEvent);

    AcquireSRWLockExclusive(&g_rimeLock);
    ShutdownRimeEngineLocked();
    ReleaseSRWLockExclusive(&g_rimeLock);

    Wh_Log(L"[Bridge] Server thread exited cleanly");
    return 0;
}

}  // namespace

// =============================================================================
// Windhawk Tool Mod Callbacks
// =============================================================================

BOOL WhTool_ModInit() {
    Wh_Log(L"[Bridge] WhTool_ModInit (PID=%lu)", GetCurrentProcessId());
    g_settings = ReadBridgeSettings();
    if (g_settings.storageDir.empty() || g_settings.userSid.empty()) {
        Wh_Log(L"[Bridge] Missing Windhawk storage path or user SID; refusing to start backend");
        return FALSE;
    }

    g_logVerbose.store(g_settings.logVerbose, std::memory_order_relaxed);
    g_stopRequested.store(false, std::memory_order_release);
    g_reinitRequested.store(false, std::memory_order_release);

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_reinitEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stopEvent || !g_reinitEvent) {
        Wh_Log(L"[Bridge] CreateEventW failed err=%lu", GetLastError());
        if (g_stopEvent) {
            CloseHandle(g_stopEvent);
            g_stopEvent = nullptr;
        }
        if (g_reinitEvent) {
            CloseHandle(g_reinitEvent);
            g_reinitEvent = nullptr;
        }
        return FALSE;
    }

    g_serverThread = CreateThread(nullptr, 0, PipeServerThreadProc, nullptr, 0, nullptr);
    if (!g_serverThread) {
        Wh_Log(L"[Bridge] CreateThread failed err=%lu", GetLastError());
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
        CloseHandle(g_reinitEvent);
        g_reinitEvent = nullptr;
        return FALSE;
    }

    return TRUE;
}

void WhTool_ModSettingsChanged() {
    BridgeSettings next = ReadBridgeSettings();
    g_logVerbose.store(next.logVerbose, std::memory_order_relaxed);

    bool needAsyncReinit = false;
    AcquireSRWLockExclusive(&g_rimeLock);
    bool dirChanged = (next.userDataDir != g_settings.userDataDir) ||
                      (next.sharedDataDir != g_settings.sharedDataDir);
    bool schemaChanged = (next.schemaId != g_settings.schemaId);
    g_settings = next;

    if (dirChanged) {
        Wh_Log(L"[Bridge] Rime data directory changed, scheduling background reinitialization");
        g_reinitRequested.store(true, std::memory_order_release);
        needAsyncReinit = true;
    } else if (schemaChanged && g_rimeApi && g_sessionId && g_rimeReady.load(std::memory_order_relaxed)) {
        g_appliedPageSize = 0;
        if (g_desiredPageSize >= 1 && g_desiredPageSize <= 10 &&
            PatchBuiltSchemaPageSize(g_settings, g_desiredPageSize)) {
            g_appliedPageSize = g_desiredPageSize;
        }
        RecreateSessionLocked(g_settings);
        Wh_Log(L"[Bridge] Switched schema to '%s' (page_size=%d)",
               Utf8ToWide(g_settings.schemaId.c_str()).c_str(), g_appliedPageSize);
    }
    ReleaseSRWLockExclusive(&g_rimeLock);

    if (needAsyncReinit && g_reinitEvent) {
        SetEvent(g_reinitEvent);
    }
}

void WhTool_ModUninit() {
    Wh_Log(L"[Bridge] WhTool_ModUninit");
    g_stopRequested.store(true, std::memory_order_release);
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_serverThread) {
        WaitForSingleObject(g_serverThread, 3000);
        CloseHandle(g_serverThread);
        g_serverThread = nullptr;
    }
    if (g_updateThread) {
        WaitForSingleObject(g_updateThread, 2000);
        CloseHandle(g_updateThread);
        g_updateThread = nullptr;
    }
    WaitForToastThreads();
    if (g_reinitEvent) {
        CloseHandle(g_reinitEvent);
        g_reinitEvent = nullptr;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
}

////////////////////////////////////////////////////////////////////////////////
// Windhawk tool mod implementation for mods which don't need to inject to other
// processes or hook other functions. Context:
// https://github.com/ramensoftware/windhawk/wiki/Mods-as-tools:-Running-mods-in-a-dedicated-process
//
// The mod will load and run in a dedicated windhawk.exe process.

bool g_isToolModProcessLauncher;
HANDLE g_toolModProcessMutex;

void WINAPI EntryPoint_Hook() {
    Wh_Log(L">");
    ExitThread(0);
}

BOOL Wh_ModInit() {
    DWORD sessionId;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId) &&
        sessionId == 0) {
        return FALSE;
    }

    bool isExcluded = false;
    bool isToolModProcess = false;
    bool isCurrentToolModProcess = false;
    int argc;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLine(), &argc);
    if (!argv) {
        Wh_Log(L"CommandLineToArgvW failed");
        return FALSE;
    }

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"-service") == 0 ||
            wcscmp(argv[i], L"-service-start") == 0 ||
            wcscmp(argv[i], L"-service-stop") == 0) {
            isExcluded = true;
            break;
        }
    }

    for (int i = 1; i < argc - 1; i++) {
        if (wcscmp(argv[i], L"-tool-mod") == 0) {
            isToolModProcess = true;
            if (wcscmp(argv[i + 1], WH_MOD_ID) == 0) {
                isCurrentToolModProcess = true;
            }
            break;
        }
    }

    LocalFree(argv);

    if (isExcluded) {
        return FALSE;
    }

    if (isCurrentToolModProcess) {
        g_toolModProcessMutex =
            CreateMutex(nullptr, TRUE, L"windhawk-tool-mod_" WH_MOD_ID);
        if (!g_toolModProcessMutex) {
            Wh_Log(L"CreateMutex failed");
            ExitProcess(1);
        }

        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            Wh_Log(L"Tool mod already running (%s)", WH_MOD_ID);
            ExitProcess(1);
        }

        if (!WhTool_ModInit()) {
            ExitProcess(1);
        }

        IMAGE_DOS_HEADER* dosHeader =
            (IMAGE_DOS_HEADER*)GetModuleHandle(nullptr);
        IMAGE_NT_HEADERS* ntHeaders =
            (IMAGE_NT_HEADERS*)((BYTE*)dosHeader + dosHeader->e_lfanew);

        DWORD entryPointRVA = ntHeaders->OptionalHeader.AddressOfEntryPoint;
        void* entryPoint = (BYTE*)dosHeader + entryPointRVA;

        Wh_SetFunctionHook(entryPoint, (void*)EntryPoint_Hook, nullptr);
        return TRUE;
    }

    if (isToolModProcess) {
        return FALSE;
    }

    g_isToolModProcessLauncher = true;
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_isToolModProcessLauncher) {
        return;
    }

    WCHAR currentProcessPath[MAX_PATH];
    switch (GetModuleFileName(nullptr, currentProcessPath,
                              ARRAYSIZE(currentProcessPath))) {
        case 0:
        case ARRAYSIZE(currentProcessPath):
            Wh_Log(L"GetModuleFileName failed");
            return;
    }

    WCHAR
    commandLine[MAX_PATH + 2 +
                (sizeof(L" -tool-mod \"" WH_MOD_ID "\"") / sizeof(WCHAR)) - 1];
    swprintf_s(commandLine, L"\"%s\" -tool-mod \"%s\"", currentProcessPath,
               WH_MOD_ID);

    HMODULE kernelModule = GetModuleHandle(L"kernelbase.dll");
    if (!kernelModule) {
        kernelModule = GetModuleHandle(L"kernel32.dll");
        if (!kernelModule) {
            Wh_Log(L"No kernelbase.dll/kernel32.dll");
            return;
        }
    }

    using CreateProcessInternalW_t = BOOL(WINAPI*)(
        HANDLE hUserToken, LPCWSTR lpApplicationName, LPWSTR lpCommandLine,
        LPSECURITY_ATTRIBUTES lpProcessAttributes,
        LPSECURITY_ATTRIBUTES lpThreadAttributes, WINBOOL bInheritHandles,
        DWORD dwCreationFlags, LPVOID lpEnvironment, LPCWSTR lpCurrentDirectory,
        LPSTARTUPINFOW lpStartupInfo,
        LPPROCESS_INFORMATION lpProcessInformation,
        PHANDLE hRestrictedUserToken);
    CreateProcessInternalW_t pCreateProcessInternalW =
        (CreateProcessInternalW_t)GetProcAddress(kernelModule,
                                                 "CreateProcessInternalW");
    if (!pCreateProcessInternalW) {
        Wh_Log(L"No CreateProcessInternalW");
        return;
    }

    STARTUPINFO si{
        .cb = sizeof(STARTUPINFO),
        .dwFlags = STARTF_FORCEOFFFEEDBACK,
    };
    PROCESS_INFORMATION pi;
    if (!pCreateProcessInternalW(nullptr, currentProcessPath, commandLine,
                                 nullptr, nullptr, FALSE, NORMAL_PRIORITY_CLASS,
                                 nullptr, nullptr, &si, &pi, nullptr)) {
        Wh_Log(L"CreateProcess failed");
        return;
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

void Wh_ModSettingsChanged() {
    if (g_isToolModProcessLauncher) {
        return;
    }

    WhTool_ModSettingsChanged();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) {
        return;
    }

    WhTool_ModUninit();
    ExitProcess(0);
}
