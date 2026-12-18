#include "lru_cache.hpp"

namespace bime {

LruCache::LruCache(size_t per_lang_capacity)
    : capacity_(per_lang_capacity == 0 ? 4096 : per_lang_capacity) {}

bool LruCache::is_cacheable_lang(bime_lang_t lang) {
    return lang == BIME_LANG_EN || lang == BIME_LANG_JA ||
           lang == BIME_LANG_KO || lang == BIME_LANG_FR;
}

bool LruCache::get_into(bime_lang_t lang, std::string_view key, std::string& out) {
    if (!is_cacheable_lang(lang) || key.empty()) {
        return false;
    }

    auto& bucket = buckets_[static_cast<size_t>(lang)];
    std::lock_guard<std::mutex> lock(bucket.mutex);
    auto it = bucket.index.find(key);
    if (it == bucket.index.end()) {
        return false;
    }

    if (it->second != bucket.items.begin()) {
        bucket.items.splice(bucket.items.begin(), bucket.items, it->second);
    }
    out = it->second->second;
    return true;
}

std::optional<std::string> LruCache::get(bime_lang_t lang, std::string_view key) {
    std::string val;
    if (!get_into(lang, key, val)) {
        return std::nullopt;
    }
    return val;
}

void LruCache::put(bime_lang_t lang, std::string_view key, std::string_view value) {
    if (!is_cacheable_lang(lang) || key.empty() || value.empty() || capacity_ == 0) {
        return;
    }

    auto& bucket = buckets_[static_cast<size_t>(lang)];
    std::lock_guard<std::mutex> lock(bucket.mutex);
    auto it = bucket.index.find(key);
    if (it != bucket.index.end()) {
        it->second->second.assign(value.data(), value.size());
        if (it->second != bucket.items.begin()) {
            bucket.items.splice(bucket.items.begin(), bucket.items, it->second);
        }
        return;
    }

    if (bucket.items.size() >= capacity_) {
        const auto& lru = bucket.items.back();
        bucket.index.erase(std::string_view(lru.first));
        bucket.items.pop_back();
    }

    bucket.items.emplace_front(std::string(key), std::string(value));
    const auto head = bucket.items.begin();
    bucket.index.emplace(std::string_view(head->first), head);
}

void LruCache::clear(bime_lang_t lang) {
    if (!is_cacheable_lang(lang)) {
        return;
    }
    auto& bucket = buckets_[static_cast<size_t>(lang)];
    std::lock_guard<std::mutex> lock(bucket.mutex);
    bucket.index.clear();
    bucket.items.clear();
}

void LruCache::clear_all() {
    for (auto& bucket : buckets_) {
        std::lock_guard<std::mutex> lock(bucket.mutex);
        bucket.index.clear();
        bucket.items.clear();
    }
}

size_t LruCache::size(bime_lang_t lang) const {
    if (!is_cacheable_lang(lang)) {
        return 0;
    }
    const auto& bucket = buckets_[static_cast<size_t>(lang)];
    std::lock_guard<std::mutex> lock(bucket.mutex);
    return bucket.items.size();
}

}  // namespace bime
