#pragma once

#include "translator_c_api.h"

#include <array>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace bime {

class LruCache {
public:
    explicit LruCache(size_t per_lang_capacity = 4096);

    std::optional<std::string> get(bime_lang_t lang, std::string_view key);
    bool get_into(bime_lang_t lang, std::string_view key, std::string& out);
    void put(bime_lang_t lang, std::string_view key, std::string_view value);
    void clear(bime_lang_t lang);
    void clear_all();
    size_t size(bime_lang_t lang) const;
    size_t capacity() const { return capacity_; }

private:
    static bool is_cacheable_lang(bime_lang_t lang);

    struct Bucket {
        using ListType = std::list<std::pair<std::string, std::string>>;
        mutable std::mutex mutex;
        // Declared before index so index (which holds string_views into items) is destroyed first.
        ListType items;
        std::unordered_map<std::string_view, ListType::iterator> index;
    };

    size_t capacity_;
    std::array<Bucket, 5> buckets_;
};

}  // namespace bime
