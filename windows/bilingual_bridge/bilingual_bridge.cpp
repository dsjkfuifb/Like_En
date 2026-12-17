#include "bilingual_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace bime {

namespace {

std::string TrimAscii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string StripYamlCommentAndQuotes(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool in_single = false;
    bool in_double = false;
    for (char c : raw) {
        if (c == '\'' && !in_double) {
            in_single = !in_single;
            continue;
        }
        if (c == '"' && !in_single) {
            in_double = !in_double;
            continue;
        }
        if (c == '#' && !in_single && !in_double) {
            break;
        }
        out.push_back(c);
    }
    out = TrimAscii(out);
    if (out.size() >= 2 &&
        ((out.front() == '"' && out.back() == '"') ||
         (out.front() == '\'' && out.back() == '\''))) {
        out = out.substr(1, out.size() - 2);
    }
    return out;
}

std::string StripYamlCommentKeepQuotes(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool in_single = false;
    bool in_double = false;
    for (char c : raw) {
        if (c == '\'' && !in_double) in_single = !in_single;
        else if (c == '"' && !in_single) in_double = !in_double;
        else if (c == '#' && !in_single && !in_double) break;
        out.push_back(c);
    }
    return TrimAscii(out);
}

std::string Unquote(const std::string& s) {
    std::string t = TrimAscii(s);
    if (t.size() >= 2 &&
        ((t.front() == '"' && t.back() == '"') ||
         (t.front() == '\'' && t.back() == '\''))) {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

bool ParseBool(const std::string& val, bool fallback) {
    const std::string low = [&]() {
        std::string r = val;
        for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return r;
    }();
    if (low == "true" || low == "yes" || low == "1") return true;
    if (low == "false" || low == "no" || low == "0") return false;
    return fallback;
}

uint32_t ParseUint32(const std::string& val, uint32_t fallback) {
    try {
        size_t idx = 0;
        const unsigned long parsed = std::stoul(val, &idx, 10);
        if (idx > 0) {
            return static_cast<uint32_t>(parsed);
        }
    } catch (...) {
    }
    return fallback;
}

float ParseFloat(const std::string& val, float fallback) {
    try {
        size_t idx = 0;
        const float parsed = std::stof(val, &idx);
        if (idx > 0) {
            return parsed;
        }
    } catch (...) {
    }
    return fallback;
}

uint32_t ParseHexRgb(const std::string& val, uint32_t fallback) {
    std::string s = TrimAscii(val);
    if (!s.empty() && s[0] == '#') {
        s = s.substr(1);
    } else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s = s.substr(2);
    }
    if (s.empty()) {
        return fallback;
    }
    try {
        size_t idx = 0;
        const unsigned long parsed = std::stoul(s, &idx, 16);
        if (idx == s.size()) {
            return static_cast<uint32_t>(parsed & 0xFFFFFFu);
        }
    } catch (...) {
    }
    return fallback;
}

bool DirectoryExistsW(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool FileExistsW(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring GetEnvVarW(const wchar_t* name) {
    const DWORD len = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) {
        return {};
    }
    std::wstring buf(len, L'\0');
    const DWORD copied = ::GetEnvironmentVariableW(name, &buf[0], len);
    if (copied == 0 || copied >= len) {
        return {};
    }
    buf.resize(copied);
    return buf;
}

std::wstring NormalizeFullPathW(const std::wstring& path) {
    if (path.empty()) return {};
    const DWORD len = ::GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (len == 0) return path;
    std::wstring buf(len, L'\0');
    const DWORD copied = ::GetFullPathNameW(path.c_str(), len, &buf[0], nullptr);
    if (copied == 0 || copied >= len) return path;
    buf.resize(copied);
    return buf;
}

std::wstring JoinPathW(const std::wstring& base, const std::wstring& rel) {
    if (base.empty()) return rel;
    if (base.back() == L'\\' || base.back() == L'/') {
        return base + rel;
    }
    return base + L"\\" + rel;
}

std::wstring StripTrailingSlashesW(std::wstring path) {
    while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) {
        if (path.size() == 3 && path[1] == L':') {
            break;
        }
        path.pop_back();
    }
    return path;
}

std::wstring ParentDirW(const std::wstring& path) {
    const std::wstring clean = StripTrailingSlashesW(path);
    const size_t pos = clean.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    if (pos == 2 && clean.size() >= 3 && clean[1] == L':') {
        return clean.substr(0, 3);
    }
    return clean.substr(0, pos);
}

std::wstring GetCurrentExeDirW() {
    wchar_t buf[MAX_PATH] = {0};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, _countof(buf));
    if (len == 0 || len >= _countof(buf)) {
        return {};
    }
    return ParentDirW(std::wstring(buf, len));
}

bool IsValidAssetsRootW(const std::wstring& candidate) {
    if (!DirectoryExistsW(candidate)) {
        return false;
    }
    return FileExistsW(JoinPathW(candidate, L"config\\bilingual.yaml")) ||
           FileExistsW(JoinPathW(candidate, L"models\\manifest.json")) ||
           DirectoryExistsW(JoinPathW(candidate, L"dicts"));
}

void LogDebugW(const std::wstring& msg) {
    ::OutputDebugStringW((L"[BilingualBridge] " + msg + L"\n").c_str());
}

}  // namespace

BilingualBridge::~BilingualBridge() {
    Shutdown();
}

std::string BilingualBridge::WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    const int needed = ::WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), &out[0], needed, nullptr, nullptr);
    return out;
}

std::wstring BilingualBridge::Utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &out[0], needed);
    return out;
}

std::string BilingualBridge::ToLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string BilingualBridge::ExtractLowerBasename(const std::string& path_or_name) {
    const size_t pos = path_or_name.find_last_of("\\/");
    std::string base = (pos == std::string::npos)
        ? path_or_name
        : path_or_name.substr(pos + 1);
    base = TrimAscii(base);
    if (base.size() >= 2 &&
        ((base.front() == '"' && base.back() == '"') ||
         (base.front() == '\'' && base.back() == '\''))) {
        base = TrimAscii(base.substr(1, base.size() - 2));
    }
    return ToLowerAscii(base);
}

bool BilingualBridge::GetFileWriteTimeW(const std::wstring& path, FILETIME* out_ft) {
    if (path.empty() || !out_ft) {
        return false;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    *out_ft = fad.ftLastWriteTime;
    return true;
}

size_t BilingualBridge::Utf8CodepointCount(const std::string& utf8) {
    size_t count = 0;
    for (unsigned char c : utf8) {
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

bime_lang_t BilingualBridge::ParseLangCode(const std::string& code) {
    const std::string upper = [&]() {
        std::string r = TrimAscii(code);
        for (char& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return r;
    }();
    if (upper == "EN") return BIME_LANG_EN;
    if (upper == "JA") return BIME_LANG_JA;
    if (upper == "KO") return BIME_LANG_KO;
    if (upper == "FR") return BIME_LANG_FR;
    return BIME_LANG_OFF;
}

BilingualConfig BilingualBridge::ParseConfigFile(const std::wstring& yaml_path) {
    BilingualConfig cfg;
    std::ifstream ifs(yaml_path.c_str());
    if (!ifs.is_open()) {
        return cfg;
    }

    std::string section;
    std::string list_key;
    bool custom_excluded_seen = false;
    bool custom_cycle_seen = false;

    std::string raw_line;
    while (std::getline(ifs, raw_line)) {
        const std::string stripped = StripYamlCommentKeepQuotes(raw_line);
        if (stripped.empty()) {
            continue;
        }

        size_t indent = 0;
        while (indent < raw_line.size() && (raw_line[indent] == ' ' || raw_line[indent] == '\t')) {
            ++indent;
        }

        if (stripped.size() >= 1 && stripped[0] == '-') {
            const std::string item = Unquote(TrimAscii(stripped.substr(1)));
            if (!item.empty()) {
                if (list_key == "excluded_processes") {
                    if (!custom_excluded_seen) {
                        cfg.excluded_processes_lower.clear();
                        custom_excluded_seen = true;
                    }
                    cfg.excluded_processes_lower.insert(ExtractLowerBasename(item));
                } else if (list_key == "cycle_langs") {
                    if (!custom_cycle_seen) {
                        cfg.cycle_langs.clear();
                        custom_cycle_seen = true;
                    }
                    cfg.cycle_langs.push_back(ParseLangCode(item));
                }
            }
            continue;
        }

        const size_t colon = stripped.find(':');
        if (colon == std::string::npos) {
            continue;
        }

        const std::string key = TrimAscii(stripped.substr(0, colon));
        const std::string val_raw = TrimAscii(stripped.substr(colon + 1));

        if (indent == 0) {
            section.clear();
            list_key.clear();
            if (val_raw.empty()) {
                section = key;
                continue;
            }
        } else if (val_raw.empty()) {
            list_key = key;
            continue;
        } else {
            list_key.clear();
        }

        const std::string val = StripYamlCommentAndQuotes(val_raw);
        if (section.empty()) {
            if (key == "enabled") {
                cfg.enabled = ParseBool(val, cfg.enabled);
            } else if (key == "default_lang") {
                cfg.default_lang = ParseLangCode(val);
            } else if (key == "cycle_langs" && val_raw.size() >= 2 &&
                       val_raw.front() == '[' && val_raw.back() == ']') {
                std::vector<bime_lang_t> parsed;
                std::stringstream ss(val_raw.substr(1, val_raw.size() - 2));
                std::string tok;
                while (std::getline(ss, tok, ',')) {
                    const std::string clean = Unquote(tok);
                    if (!clean.empty()) {
                        parsed.push_back(ParseLangCode(clean));
                    }
                }
                if (!parsed.empty()) {
                    cfg.cycle_langs = std::move(parsed);
                }
            }
        } else if (section == "performance") {
            if (key == "debounce_ms") {
                cfg.debounce_ms = ParseUint32(val, cfg.debounce_ms);
            } else if (key == "sync_commit_timeout_ms") {
                cfg.sync_commit_timeout_ms = ParseUint32(val, cfg.sync_commit_timeout_ms);
            } else if (key == "idle_unload_minutes") {
                cfg.idle_unload_minutes = ParseUint32(val, cfg.idle_unload_minutes);
            } else if (key == "lru_capacity") {
                cfg.lru_capacity = ParseUint32(val, cfg.lru_capacity);
            }
        } else if (section == "ui") {
            if (key == "max_sub_width_px") {
                cfg.ui.max_sub_width_px = ParseUint32(val, cfg.ui.max_sub_width_px);
            } else if (key == "long_sentence_chars") {
                cfg.ui.long_sentence_chars = ParseUint32(val, cfg.ui.long_sentence_chars);
            } else if (key == "long_sentence_sub_width_px") {
                cfg.ui.long_sentence_sub_width_px = ParseUint32(val, cfg.ui.long_sentence_sub_width_px);
            } else if (key == "sub_font_scale") {
                const float sc = ParseFloat(val, cfg.ui.sub_font_scale);
                cfg.ui.sub_font_scale = (std::max)(0.4f, (std::min)(1.2f, sc));
            } else if (key == "sub_text_color") {
                cfg.ui.sub_text_color_rgb = ParseHexRgb(val, cfg.ui.sub_text_color_rgb);
            } else if (key == "sub_text_highlight_color") {
                cfg.ui.sub_text_highlight_color_rgb = ParseHexRgb(val, cfg.ui.sub_text_highlight_color_rgb);
            }
        } else if (section == "privacy") {
            if (key == "silence_in_password_fields") {
                cfg.silence_in_password_fields = ParseBool(val, cfg.silence_in_password_fields);
            }
        }
    }

    if (cfg.cycle_langs.empty()) {
        cfg.cycle_langs = {BIME_LANG_EN, BIME_LANG_JA, BIME_LANG_KO, BIME_LANG_FR, BIME_LANG_OFF};
    }
    return cfg;
}

std::wstring BilingualBridge::ResolveAssetsRoot(const std::wstring& exe_dir) {
    const std::wstring env_root = GetEnvVarW(L"BIME_ASSETS_ROOT");
    if (!env_root.empty() && DirectoryExistsW(env_root)) {
        return NormalizeFullPathW(env_root);
    }

    const std::wstring self_dir = GetCurrentExeDirW();
    std::wstring base_dir = StripTrailingSlashesW(exe_dir);
    if (base_dir.empty()) {
        base_dir = self_dir;
    } else {
        base_dir = StripTrailingSlashesW(NormalizeFullPathW(base_dir));
    }

    // Prefer a validated Bilingual-IME assets directory (config/models/dicts).
    std::wstring probe = base_dir;
    for (int depth = 0; depth < 6 && !probe.empty(); ++depth) {
        const std::wstring candidate = JoinPathW(probe, L"assets");
        if (IsValidAssetsRootW(candidate)) {
            return NormalizeFullPathW(candidate);
        }
        const std::wstring parent = ParentDirW(probe);
        if (parent == probe) break;
        probe = parent;
    }

    if (!self_dir.empty() && self_dir != base_dir) {
        probe = self_dir;
        for (int depth = 0; depth < 6 && !probe.empty(); ++depth) {
            const std::wstring candidate = JoinPathW(probe, L"assets");
            if (IsValidAssetsRootW(candidate)) {
                return NormalizeFullPathW(candidate);
            }
            const std::wstring parent = ParentDirW(probe);
            if (parent == probe) break;
            probe = parent;
        }
    }

    // Fallback to any existing "assets" directory for lightweight unit tests.
    probe = base_dir;
    for (int depth = 0; depth < 6 && !probe.empty(); ++depth) {
        const std::wstring candidate = JoinPathW(probe, L"assets");
        if (DirectoryExistsW(candidate)) {
            return NormalizeFullPathW(candidate);
        }
        const std::wstring parent = ParentDirW(probe);
        if (parent == probe) break;
        probe = parent;
    }
    return NormalizeFullPathW(JoinPathW(base_dir, L"assets"));
}

std::wstring BilingualBridge::ResolveCoreDllPath(const std::wstring& exe_dir) {
    const std::wstring env_dll = GetEnvVarW(L"BIME_CORE_DLL_PATH");
    if (!env_dll.empty() && FileExistsW(env_dll)) {
        return NormalizeFullPathW(env_dll);
    }

    const std::wstring self_dir = GetCurrentExeDirW();
    std::wstring base_dir = StripTrailingSlashesW(exe_dir);
    if (base_dir.empty()) {
        base_dir = self_dir;
    } else {
        base_dir = StripTrailingSlashesW(NormalizeFullPathW(base_dir));
    }

    const std::wstring local_dll = JoinPathW(base_dir, L"translator_core.dll");
    if (FileExistsW(local_dll)) {
        return NormalizeFullPathW(local_dll);
    }

    if (!self_dir.empty() && self_dir != base_dir) {
        const std::wstring self_dll = JoinPathW(self_dir, L"translator_core.dll");
        if (FileExistsW(self_dll)) {
            return NormalizeFullPathW(self_dll);
        }
    }

    std::wstring probe = base_dir;
    for (int depth = 0; depth < 6 && !probe.empty(); ++depth) {
        const std::wstring dev_dll = JoinPathW(
            probe, L"build\\windows-x64-release\\core\\translator_core.dll");
        if (FileExistsW(dev_dll)) {
            return NormalizeFullPathW(dev_dll);
        }
        const std::wstring parent = ParentDirW(probe);
        if (parent == probe) break;
        probe = parent;
    }
    return {};
}

bool BilingualBridge::Initialize(HWND server_hwnd,
                                 UINT wm_translation_ready,
                                 const std::wstring& exe_dir) {
    Shutdown();

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        shutting_down_ = false;
        server_hwnd_ = server_hwnd;
        wm_translation_ready_ = wm_translation_ready;
    }

    const std::wstring assets_root = ResolveAssetsRoot(exe_dir);
    const std::wstring config_path = JoinPathW(assets_root, L"config\\bilingual.yaml");
    FILETIME init_mtime{};
    const bool has_mtime = GetFileWriteTimeW(config_path, &init_mtime);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        config_path_ = config_path;
        config_mtime_ = init_mtime;
        has_config_mtime_ = has_mtime;
        config_ = ParseConfigFile(config_path);
    }

    const std::wstring dll_path = ResolveCoreDllPath(exe_dir);
    if (dll_path.empty() || !FileExistsW(dll_path)) {
        LogDebugW(L"translator_core.dll not found; running in Chinese-only fallback mode.");
        return false;
    }

    HMODULE mod = nullptr;
    bool loaded_fresh = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        mod = dll_module_;
    }

    if (!mod) {
        mod = ::LoadLibraryExW(
            dll_path.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!mod) {
            const std::wstring dll_dir = ParentDirW(dll_path);
            ::SetDllDirectoryW(dll_dir.c_str());
            mod = ::LoadLibraryW(dll_path.c_str());
            ::SetDllDirectoryW(nullptr);
        }
        if (!mod) {
            LogDebugW(L"Failed to LoadLibrary translator_core.dll from: " + dll_path);
            return false;
        }
        loaded_fresh = true;
    }

    ApiFunctions fns;
    fns.create = reinterpret_cast<ApiFunctions::PfnCreate>(::GetProcAddress(mod, "bime_create"));
    fns.destroy = reinterpret_cast<ApiFunctions::PfnDestroy>(::GetProcAddress(mod, "bime_destroy"));
    fns.switch_language = reinterpret_cast<ApiFunctions::PfnSwitchLang>(::GetProcAddress(mod, "bime_switch_language"));
    fns.get_language = reinterpret_cast<ApiFunctions::PfnGetLang>(::GetProcAddress(mod, "bime_get_language"));
    fns.lookup_dict_batch = reinterpret_cast<ApiFunctions::PfnLookupBatch>(::GetProcAddress(mod, "bime_lookup_dict_batch"));
    fns.translate_async = reinterpret_cast<ApiFunctions::PfnTranslateAsync>(::GetProcAddress(mod, "bime_translate_async"));
    fns.translate_sync = reinterpret_cast<ApiFunctions::PfnTranslateSync>(::GetProcAddress(mod, "bime_translate_sync"));
    fns.notify_idle_tick = reinterpret_cast<ApiFunctions::PfnIdleTick>(::GetProcAddress(mod, "bime_notify_idle_tick"));
    fns.free_result = reinterpret_cast<ApiFunctions::PfnFreeResult>(::GetProcAddress(mod, "bime_free_result"));

    if (!fns.create || !fns.destroy || !fns.switch_language || !fns.get_language ||
        !fns.lookup_dict_batch || !fns.translate_async || !fns.translate_sync ||
        !fns.notify_idle_tick || !fns.free_result) {
        LogDebugW(L"translator_core.dll is missing required bime_* C-ABI exports.");
        if (loaded_fresh) {
            ::FreeLibrary(mod);
        }
        return false;
    }

    const std::string assets_utf8 = WideToUtf8(assets_root);
    bime_init_config_t init_cfg{};
    init_cfg.assets_root_utf8 = assets_utf8.c_str();
    init_cfg.model_manifest_utf8 = "models/manifest.json";
    init_cfg.initial_lang = config_.enabled ? config_.default_lang : BIME_LANG_OFF;
    init_cfg.debounce_ms = config_.debounce_ms;
    init_cfg.idle_unload_minutes = config_.idle_unload_minutes;
    init_cfg.lru_capacity = config_.lru_capacity;

    bime_handle_t* handle = nullptr;
    const bime_status_t st = fns.create(&init_cfg, &BilingualBridge::OnAsyncTranslation, this, &handle);
    if (st != BIME_OK || !handle) {
        LogDebugW(L"bime_create failed; running in Chinese-only fallback mode.");
        if (loaded_fresh) {
            ::FreeLibrary(mod);
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    dll_module_ = mod;
    core_handle_ = handle;
    api_ = fns;
    current_lang_ = init_cfg.initial_lang;
    return true;
}

void BilingualBridge::Shutdown() {
    bime_handle_t* handle = nullptr;
    ApiFunctions::PfnDestroy destroy_fn = nullptr;

    {
        std::unique_lock<std::mutex> lock(state_mutex_);
        shutting_down_ = true;
        inflight_cv_.wait(lock, [this]() { return inflight_api_calls_ == 0; });
        handle = core_handle_;
        destroy_fn = api_.destroy;
        core_handle_ = nullptr;
        // Keep dll_module_ loaded until process exit: dnnl.dll/ctranslate2.dll link
        // VCOMP140.DLL (MSVC OpenMP), whose background worker threads cannot safely
        // survive FreeLibrary unmapping before ExitProcess.
        current_candidates_.clear();
        current_sub_texts_.clear();
        pending_async_.reset();
        has_pending_async_ = false;
        current_lang_ = BIME_LANG_OFF;
    }

    if (handle && destroy_fn) {
        destroy_fn(handle);
    }
}

bool BilingualBridge::TryAcquireApi(bime_handle_t*& out_handle, ApiFunctions& out_api) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (shutting_down_ || !core_handle_) {
        return false;
    }
    ++inflight_api_calls_;
    out_handle = core_handle_;
    out_api = api_;
    return true;
}

void BilingualBridge::ReleaseApi() {
    std::lock_guard<std::mutex> lock(state_mutex_);
    --inflight_api_calls_;
    if (inflight_api_calls_ == 0 && shutting_down_) {
        inflight_cv_.notify_all();
    }
}

bool BilingualBridge::IsLoaded() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return core_handle_ != nullptr;
}

void BilingualBridge::SetSessionPasswordMode(DWORD session_id, bool is_password) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    session_password_[session_id] = is_password;
    if (is_password) {
        current_candidates_.clear();
        current_sub_texts_.clear();
        pending_async_.reset();
        has_pending_async_ = false;
        ++current_seq_id_;
    }
}

void BilingualBridge::SetSessionAppName(DWORD session_id, const std::string& app_name) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (app_name.empty()) {
        return;
    }
    session_apps_lower_[session_id] = ExtractLowerBasename(app_name);
}

void BilingualBridge::RemoveSession(DWORD session_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    session_password_.erase(session_id);
    session_apps_lower_.erase(session_id);
}

bool BilingualBridge::IsSessionSilentLocked(DWORD session_id) const {
    if (!config_.enabled || !core_handle_ || current_lang_ == BIME_LANG_OFF) {
        return true;
    }
    if (config_.silence_in_password_fields) {
        auto pit = session_password_.find(session_id);
        if (pit != session_password_.end() && pit->second) {
            return true;
        }
    }
    auto ait = session_apps_lower_.find(session_id);
    if (ait != session_apps_lower_.end() && !ait->second.empty()) {
        if (config_.excluded_processes_lower.count(ait->second) > 0) {
            return true;
        }
        // Also match without ".exe" suffix in case client_app omits or includes extension.
        const std::string& app = ait->second;
        if (app.size() > 4 && app.compare(app.size() - 4, 4, ".exe") == 0) {
            if (config_.excluded_processes_lower.count(app.substr(0, app.size() - 4)) > 0) {
                return true;
            }
        } else {
            if (config_.excluded_processes_lower.count(app + ".exe") > 0) {
                return true;
            }
        }
    }
    return false;
}

bool BilingualBridge::IsSessionSilent(DWORD session_id) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return IsSessionSilentLocked(session_id);
}

void BilingualBridge::OnCandidatesUpdated(DWORD session_id,
                                          const std::vector<std::string>& candidates_utf8) {
    (void)ReloadConfigIfChanged();
    uint64_t seq_id = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        active_session_id_ = session_id;
        seq_id = ++current_seq_id_;
        pending_async_.reset();
        has_pending_async_ = false;

        if (candidates_utf8.empty() || IsSessionSilentLocked(session_id)) {
            current_candidates_.clear();
            current_sub_texts_.clear();
            return;
        }

        current_candidates_ = candidates_utf8;
        current_sub_texts_.assign(candidates_utf8.size(), "");
    }

    bime_handle_t* handle = nullptr;
    ApiFunctions api;
    if (!TryAcquireApi(handle, api)) {
        return;
    }

    std::vector<const char*> ptrs;
    ptrs.reserve(candidates_utf8.size());
    for (const auto& s : candidates_utf8) {
        ptrs.push_back(s.c_str());
    }

    bime_batch_result_t* res = nullptr;
    const bime_status_t st = api.lookup_dict_batch(
        handle, seq_id, ptrs.data(), ptrs.size(), &res);

    std::vector<std::string> sub_texts(candidates_utf8.size());
    bool needs_async = false;
    if (st == BIME_OK && res) {
        const size_t n = (std::min)(res->count, candidates_utf8.size());
        for (size_t i = 0; i < n; ++i) {
            if (res->items && res->items[i].text_utf8 && res->items[i].text_utf8[0] != '\0') {
                sub_texts[i] = res->items[i].text_utf8;
            } else if (Utf8CodepointCount(candidates_utf8[i]) > 1) {
                needs_async = true;
            }
        }
        api.free_result(res);
    }

    bool still_current = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        ++stats_.tier1_calls;
        if (!shutting_down_ && seq_id == current_seq_id_ && !IsSessionSilentLocked(session_id)) {
            current_sub_texts_ = std::move(sub_texts);
            still_current = true;
            has_pending_async_ = needs_async;
        }
    }

    if (still_current && needs_async) {
        const bime_status_t ast = api.translate_async(
            handle, seq_id, ptrs.data(), ptrs.size());
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (ast == BIME_OK) {
            ++stats_.tier2_async_calls;
        } else if (seq_id == current_seq_id_) {
            has_pending_async_ = false;
        }
    }

    ReleaseApi();
}

void BilingualBridge::OnAsyncTranslation(bime_batch_result_t* result, void* user_data) {
    if (!result || !user_data) {
        return;
    }
    auto* self = static_cast<BilingualBridge*>(user_data);
    self->HandleAsyncCallback(result);
}

void BilingualBridge::HandleAsyncCallback(bime_batch_result_t* result) {
    PendingAsyncResult pending;
    pending.seq_id = result->seq_id;
    pending.lang = result->lang;
    pending.texts.resize(result->count);
    for (size_t i = 0; i < result->count; ++i) {
        if (result->items && result->items[i].text_utf8) {
            pending.texts[i] = result->items[i].text_utf8;
        }
    }

    ApiFunctions::PfnFreeResult free_fn = nullptr;
    HWND target_hwnd = nullptr;
    UINT msg_id = 0;
    bool should_post = false;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        free_fn = api_.free_result;
        if (!shutting_down_ &&
            pending.seq_id == current_seq_id_ &&
            pending.lang == current_lang_ &&
            !IsSessionSilentLocked(active_session_id_)) {
            pending_async_ = std::move(pending);
            ++stats_.async_ready_msgs;
            target_hwnd = server_hwnd_;
            msg_id = wm_translation_ready_;
            should_post = (target_hwnd != nullptr && msg_id != 0);
        }
    }

    if (free_fn) {
        free_fn(result);
    }

    if (should_post) {
        ::PostMessageW(target_hwnd, msg_id, static_cast<WPARAM>(pending.seq_id), 0);
    }
}

bool BilingualBridge::OnTranslationReady(uint64_t seq_id) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!pending_async_.has_value()) {
        if (seq_id == current_seq_id_ || IsSessionSilentLocked(active_session_id_)) {
            has_pending_async_ = false;
        }
        return false;
    }
    if (pending_async_->seq_id != seq_id ||
        seq_id != current_seq_id_ ||
        pending_async_->lang != current_lang_ ||
        IsSessionSilentLocked(active_session_id_)) {
        pending_async_.reset();
        if (seq_id == current_seq_id_ || IsSessionSilentLocked(active_session_id_)) {
            has_pending_async_ = false;
        }
        return false;
    }

    const size_t n = (std::min)(current_sub_texts_.size(), pending_async_->texts.size());
    bool updated = false;
    for (size_t i = 0; i < n; ++i) {
        if (!pending_async_->texts[i].empty() &&
            current_sub_texts_[i] != pending_async_->texts[i]) {
            current_sub_texts_[i] = pending_async_->texts[i];
            updated = true;
        }
    }
    pending_async_.reset();
    has_pending_async_ = false;
    return updated;
}

std::string BilingualBridge::ResolveCommitTranslation(DWORD session_id,
                                                      size_t candidate_idx,
                                                      const std::string& candidate_zh_utf8) {
    if (candidate_zh_utf8.empty()) {
        return {};
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (IsSessionSilentLocked(session_id)) {
            return candidate_zh_utf8;
        }
        if (candidate_idx < current_candidates_.size() &&
            candidate_idx < current_sub_texts_.size() &&
            current_candidates_[candidate_idx] == candidate_zh_utf8 &&
            !current_sub_texts_[candidate_idx].empty()) {
            return current_sub_texts_[candidate_idx];
        }
    }

    bime_handle_t* handle = nullptr;
    ApiFunctions api;
    if (!TryAcquireApi(handle, api)) {
        return candidate_zh_utf8;
    }

    std::string out = candidate_zh_utf8;
    bime_batch_result_t* res = nullptr;
    const bime_status_t st = api.translate_sync(
        handle, candidate_zh_utf8.c_str(), config_.sync_commit_timeout_ms, &res);

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        ++stats_.tier2_sync_calls;
    }

    if (st == BIME_OK && res && res->count > 0 && res->items &&
        res->items[0].text_utf8 && res->items[0].text_utf8[0] != '\0') {
        out = res->items[0].text_utf8;
    }
    if (res) {
        api.free_result(res);
    }

    ReleaseApi();
    return out;
}

bime_lang_t BilingualBridge::CycleLanguage(DWORD session_id) {
    bime_lang_t next_lang = BIME_LANG_OFF;
    std::vector<std::string> candidates_snapshot;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!config_.enabled) {
            return BIME_LANG_OFF;
        }
        size_t next_idx = 0;
        for (size_t i = 0; i < config_.cycle_langs.size(); ++i) {
            if (config_.cycle_langs[i] == current_lang_) {
                next_idx = (i + 1) % config_.cycle_langs.size();
                break;
            }
        }
        next_lang = config_.cycle_langs[next_idx];
        current_lang_ = next_lang;
        ++current_seq_id_;
        pending_async_.reset();
        has_pending_async_ = false;
        if (next_lang == BIME_LANG_OFF) {
            current_sub_texts_.clear();
        } else {
            candidates_snapshot = current_candidates_;
        }
    }

    bime_handle_t* handle = nullptr;
    ApiFunctions api;
    if (TryAcquireApi(handle, api)) {
        (void)api.switch_language(handle, next_lang);
        ReleaseApi();
    }

    if (next_lang != BIME_LANG_OFF && !candidates_snapshot.empty()) {
        OnCandidatesUpdated(session_id, candidates_snapshot);
    }
    return next_lang;
}

bool BilingualBridge::IsEnabled() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return config_.enabled;
}

void BilingualBridge::SetEnabled(bool enabled) {
    bime_lang_t switch_to = BIME_LANG_OFF;
    bool need_switch = false;
    DWORD session_id = 0;
    std::vector<std::string> candidates_snapshot;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        config_.enabled = enabled;
        ++current_seq_id_;
        pending_async_.reset();
        has_pending_async_ = false;
        session_id = active_session_id_;
        if (!enabled) {
            current_sub_texts_.clear();
        } else {
            if (current_lang_ == BIME_LANG_OFF) {
                current_lang_ = (config_.default_lang != BIME_LANG_OFF)
                    ? config_.default_lang
                    : BIME_LANG_EN;
                switch_to = current_lang_;
                need_switch = true;
            }
            candidates_snapshot = current_candidates_;
        }
    }

    if (need_switch) {
        bime_handle_t* handle = nullptr;
        ApiFunctions api;
        if (TryAcquireApi(handle, api)) {
            (void)api.switch_language(handle, switch_to);
            ReleaseApi();
        }
    }

    if (enabled && !candidates_snapshot.empty()) {
        OnCandidatesUpdated(session_id, candidates_snapshot);
    }
}

bool BilingualBridge::ToggleEnabled() {
    const bool target = !IsEnabled();
    SetEnabled(target);
    return IsEnabled();
}

void BilingualBridge::SetLanguage(bime_lang_t lang) {
    DWORD session_id = 0;
    std::vector<std::string> candidates_snapshot;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lang != BIME_LANG_OFF && !config_.enabled) {
            config_.enabled = true;
        }
        current_lang_ = lang;
        ++current_seq_id_;
        pending_async_.reset();
        has_pending_async_ = false;
        session_id = active_session_id_;
        if (lang == BIME_LANG_OFF) {
            current_sub_texts_.clear();
        } else {
            candidates_snapshot = current_candidates_;
        }
    }

    bime_handle_t* handle = nullptr;
    ApiFunctions api;
    if (TryAcquireApi(handle, api)) {
        (void)api.switch_language(handle, lang);
        ReleaseApi();
    }

    if (lang != BIME_LANG_OFF && !candidates_snapshot.empty()) {
        OnCandidatesUpdated(session_id, candidates_snapshot);
    }
}

bool BilingualBridge::UnloadModelsNow() {
    bime_handle_t* handle = nullptr;
    ApiFunctions api;
    if (!TryAcquireApi(handle, api)) {
        return false;
    }

    bime_lang_t prev_lang = BIME_LANG_OFF;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        prev_lang = current_lang_;
        ++current_seq_id_;
        pending_async_.reset();
        has_pending_async_ = false;
    }

    // Switch core to BIME_LANG_OFF so TranslatorCore's worker thread runs
    // Ct2Backend::on_language_changed(BIME_LANG_OFF) -> unload_all(), wait briefly
    // for worker wakeup before restoring Tier-1 dict language (lazy-reloads NMT later).
    (void)api.switch_language(handle, BIME_LANG_OFF);
    ::Sleep(150);
    if (prev_lang != BIME_LANG_OFF) {
        (void)api.switch_language(handle, prev_lang);
    }

    ReleaseApi();
    LogDebugW(L"BIME_UNLOAD_MODELS: released NMT model memory");
    return true;
}

bool BilingualBridge::ReloadConfig() {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        path = config_path_;
    }
    if (path.empty() || !FileExistsW(path)) {
        return false;
    }

    const BilingualConfig parsed = ParseConfigFile(path);
    FILETIME ft{};
    const bool has_ft = GetFileWriteTimeW(path, &ft);

    bool need_switch = false;
    bime_lang_t switch_to = BIME_LANG_OFF;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        const bime_lang_t prev_default_lang = config_.default_lang;
        config_ = parsed;
        if (has_ft) {
            config_mtime_ = ft;
            has_config_mtime_ = true;
        }
        ++current_seq_id_;
        pending_async_.reset();
        has_pending_async_ = false;
        if (config_.enabled &&
            ((current_lang_ == BIME_LANG_OFF && config_.default_lang != BIME_LANG_OFF) ||
             config_.default_lang != prev_default_lang)) {
            current_lang_ = config_.default_lang;
            switch_to = current_lang_;
            need_switch = true;
        }
        if (IsSessionSilentLocked(active_session_id_)) {
            current_sub_texts_.clear();
        }
    }

    if (need_switch) {
        bime_handle_t* handle = nullptr;
        ApiFunctions api;
        if (TryAcquireApi(handle, api)) {
            (void)api.switch_language(handle, switch_to);
            ReleaseApi();
        }
    }
    LogDebugW(L"BIME_RELOAD_CONFIG: reloaded bilingual.yaml");
    return true;
}

bool BilingualBridge::ReloadConfigIfChanged() {
    std::wstring path;
    FILETIME prev_ft{};
    bool had_ft = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        path = config_path_;
        prev_ft = config_mtime_;
        had_ft = has_config_mtime_;
    }
    if (path.empty()) {
        return false;
    }

    FILETIME cur_ft{};
    if (!GetFileWriteTimeW(path, &cur_ft)) {
        return false;
    }
    if (had_ft && ::CompareFileTime(&cur_ft, &prev_ft) == 0) {
        return false;
    }
    return ReloadConfig();
}

bime_lang_t BilingualBridge::GetCurrentLanguage() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return current_lang_;
}

uint64_t BilingualBridge::GetCurrentSeqId() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return current_seq_id_;
}

bool BilingualBridge::HasPendingAsync() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (shutting_down_ || IsSessionSilentLocked(active_session_id_)) {
        return false;
    }
    return has_pending_async_;
}

std::string BilingualBridge::GetLanguageBadge() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!config_.enabled || !core_handle_) {
        return {};
    }
    switch (current_lang_) {
        case BIME_LANG_EN: return "[EN]";
        case BIME_LANG_JA: return "[JA]";
        case BIME_LANG_KO: return "[KO]";
        case BIME_LANG_FR: return "[FR]";
        case BIME_LANG_OFF:
        default:
            return {};
    }
}

std::vector<std::string> BilingualBridge::GetCurrentSubTexts() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return current_sub_texts_;
}

BilingualUIConfig BilingualBridge::GetUIConfig() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return config_.ui;
}

BilingualUIState BilingualBridge::GetUIState() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    BilingualUIState state;
    state.config = config_.ui;
    if (!config_.enabled || !core_handle_ || current_lang_ == BIME_LANG_OFF ||
        IsSessionSilentLocked(active_session_id_)) {
        return state;
    }

    switch (current_lang_) {
        case BIME_LANG_EN: state.lang_badge = L"[EN]"; break;
        case BIME_LANG_JA: state.lang_badge = L"[JA]"; break;
        case BIME_LANG_KO: state.lang_badge = L"[KO]"; break;
        case BIME_LANG_FR: state.lang_badge = L"[FR]"; break;
        case BIME_LANG_OFF:
        default:
            break;
    }

    state.sub_texts.reserve(current_sub_texts_.size());
    for (const auto& s : current_sub_texts_) {
        state.sub_texts.push_back(Utf8ToWide(s));
    }
    return state;
}

void BilingualBridge::NotifyIdleTick() {
    (void)ReloadConfigIfChanged();
    bime_handle_t* handle = nullptr;
    ApiFunctions api;
    if (!TryAcquireApi(handle, api)) {
        return;
    }
    api.notify_idle_tick(handle);
    ReleaseApi();
}

BilingualBridge::Stats BilingualBridge::GetStats() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return stats_;
}

}  // namespace bime
