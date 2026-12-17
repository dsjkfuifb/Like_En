#pragma once

#include "dict_store.hpp"
#include "translator_c_api.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bime {

class LanguageManager {
public:
    explicit LanguageManager(std::string assets_root_utf8);

    static bool is_valid_lang(bime_lang_t lang);
    static const char* lang_code(bime_lang_t lang);

    // Switches active language, atomically bumps epoch seq_id, and hot-swaps DictStore handle.
    bime_status_t switch_language(bime_lang_t lang);

    bime_lang_t active_lang() const;
    uint64_t epoch_seq() const;
    bool is_dict_open() const;

    std::optional<std::string> lookup_dict(const char* word_zh_utf8) const;
    std::vector<std::optional<std::string>> lookup_dict_batch(
        const char* const* words_zh_utf8,
        size_t count) const;

private:
    std::string dict_path_for(bime_lang_t lang) const;

    std::string assets_root_utf8_;
    std::atomic<bime_lang_t> active_lang_{BIME_LANG_OFF};
    std::atomic<uint64_t> epoch_seq_{1};
    mutable std::mutex switch_mutex_;
    DictStore dict_store_;
};

}  // namespace bime
