#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../core/include/translator_c_api.h"

namespace bime {

struct BilingualUIConfig {
    uint32_t max_sub_width_px = 160;
    uint32_t long_sentence_chars = 6;
    uint32_t long_sentence_sub_width_px = 320;
    float sub_font_scale = 0.75f;
    uint32_t sub_text_color_rgb = 0x6B7280;            // 0xRRGGBB
    uint32_t sub_text_highlight_color_rgb = 0x374151;  // 0xRRGGBB
};

struct BilingualUIState {
    std::vector<std::wstring> sub_texts;  // UTF-16, 1:1 with candidates
    std::wstring lang_badge;              // L"[EN]", L"[JA]", L"[KO]", L"[FR]", or L""
    BilingualUIConfig config;
};

struct BilingualConfig {
    bool enabled = true;
    bime_lang_t default_lang = BIME_LANG_EN;
    std::vector<bime_lang_t> cycle_langs = {
        BIME_LANG_EN, BIME_LANG_JA, BIME_LANG_KO, BIME_LANG_FR, BIME_LANG_OFF};
    uint32_t debounce_ms = 150;
    uint32_t sync_commit_timeout_ms = 400;
    uint32_t idle_unload_minutes = 10;
    uint32_t lru_capacity = 4096;
    bool silence_in_password_fields = true;
    std::unordered_set<std::string> excluded_processes_lower = {
        "keepassxc.exe", "1password.exe", "bitwarden.exe"};
    BilingualUIConfig ui;
};

class BilingualBridge {
public:
    struct Stats {
        uint64_t tier1_calls = 0;
        uint64_t tier2_async_calls = 0;
        uint64_t tier2_sync_calls = 0;
        uint64_t async_ready_msgs = 0;
    };

    BilingualBridge() = default;
    ~BilingualBridge();

    BilingualBridge(const BilingualBridge&) = delete;
    BilingualBridge& operator=(const BilingualBridge&) = delete;

    // Dynamically loads translator_core.dll and initializes core handle.
    // Returns false and degrades gracefully to Chinese-only if DLL/assets are missing.
    bool Initialize(HWND server_hwnd,
                    UINT wm_translation_ready,
                    const std::wstring& exe_dir);

    void Shutdown();

    bool IsLoaded() const;

    void SetSessionPasswordMode(DWORD session_id, bool is_password);
    void SetSessionAppName(DWORD session_id, const std::string& app_name);
    void RemoveSession(DWORD session_id);
    bool IsSessionSilent(DWORD session_id) const;

    void OnCandidatesUpdated(DWORD session_id,
                             const std::vector<std::string>& candidates_utf8);

    // Merges pending async result if seq_id matches current active page.
    // Returns true if UI should redraw.
    bool OnTranslationReady(uint64_t seq_id);

    // Resolves translation for Shift+Space / Shift+1..5 commit.
    // Uses 0ms cache/Tier1/async hit when available, else bounded sync NMT,
    // falling back to candidate_zh_utf8 on timeout, error, or silent mode.
    std::string ResolveCommitTranslation(DWORD session_id,
                                         size_t candidate_idx,
                                         const std::string& candidate_zh_utf8);

    // Cycles active language through config.cycle_langs and refreshes active page.
    bime_lang_t CycleLanguage(DWORD session_id);

    // Phase 4 tray controls, manual model unload, and bilingual.yaml hot-reload.
    bool IsEnabled() const;
    void SetEnabled(bool enabled);
    bool ToggleEnabled();
    void SetLanguage(bime_lang_t lang);
    bool UnloadModelsNow();
    bool ReloadConfig();
    bool ReloadConfigIfChanged();

    bime_lang_t GetCurrentLanguage() const;
    uint64_t GetCurrentSeqId() const;
    bool HasPendingAsync() const;
    std::string GetLanguageBadge() const;
    std::vector<std::string> GetCurrentSubTexts() const;
    BilingualUIConfig GetUIConfig() const;
    BilingualUIState GetUIState() const;
    void NotifyIdleTick();
    Stats GetStats() const;

private:
    struct PendingAsyncResult {
        uint64_t seq_id = 0;
        bime_lang_t lang = BIME_LANG_OFF;
        std::vector<std::string> texts;
    };

    struct ApiFunctions {
        using PfnCreate = bime_status_t (*)(const bime_init_config_t*, bime_async_cb_t, void*, bime_handle_t**);
        using PfnDestroy = void (*)(bime_handle_t*);
        using PfnSwitchLang = bime_status_t (*)(bime_handle_t*, bime_lang_t);
        using PfnGetLang = bime_lang_t (*)(const bime_handle_t*);
        using PfnLookupBatch = bime_status_t (*)(bime_handle_t*, uint64_t, const char* const*, size_t, bime_batch_result_t**);
        using PfnTranslateAsync = bime_status_t (*)(bime_handle_t*, uint64_t, const char* const*, size_t);
        using PfnTranslateSync = bime_status_t (*)(bime_handle_t*, const char*, uint32_t, bime_batch_result_t**);
        using PfnIdleTick = void (*)(bime_handle_t*);
        using PfnFreeResult = void (*)(bime_batch_result_t*);

        PfnCreate create = nullptr;
        PfnDestroy destroy = nullptr;
        PfnSwitchLang switch_language = nullptr;
        PfnGetLang get_language = nullptr;
        PfnLookupBatch lookup_dict_batch = nullptr;
        PfnTranslateAsync translate_async = nullptr;
        PfnTranslateSync translate_sync = nullptr;
        PfnIdleTick notify_idle_tick = nullptr;
        PfnFreeResult free_result = nullptr;
    };

    static void OnAsyncTranslation(bime_batch_result_t* result, void* user_data);
    void HandleAsyncCallback(bime_batch_result_t* result);

    bool TryAcquireApi(bime_handle_t*& out_handle, ApiFunctions& out_api);
    void ReleaseApi();
    bool IsSessionSilentLocked(DWORD session_id) const;

    static BilingualConfig ParseConfigFile(const std::wstring& yaml_path);
    static std::wstring ResolveAssetsRoot(const std::wstring& exe_dir);
    static std::wstring ResolveCoreDllPath(const std::wstring& exe_dir);
    static std::string WideToUtf8(const std::wstring& ws);
    static std::wstring Utf8ToWide(const std::string& utf8);
    static std::string ToLowerAscii(const std::string& s);
    static std::string ExtractLowerBasename(const std::string& path_or_name);
    static size_t Utf8CodepointCount(const std::string& utf8);
    static bime_lang_t ParseLangCode(const std::string& code);
    static bool GetFileWriteTimeW(const std::wstring& path, FILETIME* out_ft);

    HWND server_hwnd_ = nullptr;
    UINT wm_translation_ready_ = 0;
    std::wstring config_path_;
    FILETIME config_mtime_{};
    bool has_config_mtime_ = false;
    BilingualConfig config_;

    HMODULE dll_module_ = nullptr;
    bime_handle_t* core_handle_ = nullptr;
    ApiFunctions api_;

    mutable std::mutex state_mutex_;
    std::condition_variable inflight_cv_;
    bool shutting_down_ = false;
    int inflight_api_calls_ = 0;

    bime_lang_t current_lang_ = BIME_LANG_OFF;
    uint64_t current_seq_id_ = 0;
    bool has_pending_async_ = false;
    DWORD active_session_id_ = 0;
    std::vector<std::string> current_candidates_;
    std::vector<std::string> current_sub_texts_;
    std::optional<PendingAsyncResult> pending_async_;

    std::unordered_map<DWORD, bool> session_password_;
    std::unordered_map<DWORD, std::string> session_apps_lower_;
    Stats stats_;
};

}  // namespace bime
