#include "language_manager.hpp"

#include <filesystem>
#include <spdlog/spdlog.h>

namespace bime {

LanguageManager::LanguageManager(std::string assets_root_utf8)
    : assets_root_utf8_(std::move(assets_root_utf8)) {}

bool LanguageManager::is_valid_lang(bime_lang_t lang) {
    return lang == BIME_LANG_OFF || lang == BIME_LANG_EN ||
           lang == BIME_LANG_JA || lang == BIME_LANG_KO ||
           lang == BIME_LANG_FR;
}

const char* LanguageManager::lang_code(bime_lang_t lang) {
    switch (lang) {
        case BIME_LANG_EN: return "en";
        case BIME_LANG_JA: return "ja";
        case BIME_LANG_KO: return "ko";
        case BIME_LANG_FR: return "fr";
        case BIME_LANG_OFF:
        default:
            return "off";
    }
}

std::string LanguageManager::dict_path_for(bime_lang_t lang) const {
    const std::string filename = std::string("dict_") + lang_code(lang) + ".db";
    std::filesystem::path p(assets_root_utf8_);
    p /= "dicts";
    p /= filename;
    return p.u8string();
}

bime_status_t LanguageManager::switch_language(bime_lang_t lang) {
    if (!is_valid_lang(lang)) {
        return BIME_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(switch_mutex_);
    // Always bump epoch atomically to invalidate any pending/in-flight async NMT work.
    epoch_seq_.fetch_add(1, std::memory_order_acq_rel);

    // Close existing dictionary handle first so at most one SQLite handle is open.
    dict_store_.close();
    active_lang_.store(lang, std::memory_order_release);

    if (lang == BIME_LANG_OFF) {
        return BIME_OK;
    }

    const std::string db_path = dict_path_for(lang);
    std::string err;
    if (!dict_store_.open(db_path, &err)) {
        // Non-fatal: Tier 2 NMT or test harnesses without dicts can still operate.
        spdlog::warn("DictStore failed to open '{}': {}", db_path, err);
    }
    return BIME_OK;
}

bime_lang_t LanguageManager::active_lang() const {
    return active_lang_.load(std::memory_order_acquire);
}

uint64_t LanguageManager::epoch_seq() const {
    return epoch_seq_.load(std::memory_order_acquire);
}

bool LanguageManager::is_dict_open() const {
    return dict_store_.is_open();
}

std::optional<std::string> LanguageManager::lookup_dict(const char* word_zh_utf8) const {
    if (active_lang() == BIME_LANG_OFF) {
        return std::nullopt;
    }
    return dict_store_.lookup(word_zh_utf8);
}

std::vector<std::optional<std::string>> LanguageManager::lookup_dict_batch(
    const char* const* words_zh_utf8,
    size_t count) const {
    if (active_lang() == BIME_LANG_OFF) {
        return std::vector<std::optional<std::string>>(count);
    }
    return dict_store_.lookup_batch(words_zh_utf8, count);
}

}  // namespace bime
