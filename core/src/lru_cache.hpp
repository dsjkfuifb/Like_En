#pragma once

#include "translator_c_api.h"

#include <array>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace bime {

class LruCache {
public:
    explicit LruCache(size_t per_lang_capacity = 4096);

    std::optional<std::string> get(bime_lang_t lang, const std::string& key);
    void put(bime_lang_t lang, const std::string& key, const std::string& value);
    void clear(bime_lang_t lang);
    void clear_all();
    size_t size(bime_lang_t lang) const;

private:
    static bool is_cacheable_lang(bime_lang_t lang);

    struct Bucket {
        using ListType = std::list<std::pair<std::string, std::string>>;
        ListType items;
        std::unordered_map<std::string, ListType::iterator> index;
    };

    size_t capacity_;
    mutable std::mutex mutex_;
    std::array<Bucket, 5> buckets_;
};

}  // namespace bime
