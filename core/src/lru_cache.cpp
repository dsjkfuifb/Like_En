#include "lru_cache.hpp"

namespace bime {

LruCache::LruCache(size_t per_lang_capacity)
    : capacity_(per_lang_capacity == 0 ? 4096 : per_lang_capacity) {}

bool LruCache::is_cacheable_lang(bime_lang_t lang) {
    return lang == BIME_LANG_EN || lang == BIME_LANG_JA ||
           lang == BIME_LANG_KO || lang == BIME_LANG_FR;
}

std::optional<std::string> LruCache::get(bime_lang_t lang, const std::string& key) {
    if (!is_cacheable_lang(lang) || key.empty()) {
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto& bucket = buckets_[static_cast<size_t>(lang)];
    auto it = bucket.index.find(key);
    if (it == bucket.index.end()) {
        return std::nullopt;
    }

    bucket.items.splice(bucket.items.begin(), bucket.items, it->second);
    return it->second->second;
}

void LruCache::put(bime_lang_t lang, const std::string& key, const std::string& value) {
    if (!is_cacheable_lang(lang) || key.empty() || value.empty() || capacity_ == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    auto& bucket = buckets_[static_cast<size_t>(lang)];
    auto it = bucket.index.find(key);
    if (it != bucket.index.end()) {
        it->second->second = value;
        bucket.items.splice(bucket.items.begin(), bucket.items, it->second);
        return;
    }

    if (bucket.items.size() >= capacity_) {
        const auto& lru = bucket.items.back();
        bucket.index.erase(lru.first);
        bucket.items.pop_back();
    }

    bucket.items.emplace_front(key, value);
    bucket.index.emplace(bucket.items.front().first, bucket.items.begin());
}

void LruCache::clear(bime_lang_t lang) {
    if (!is_cacheable_lang(lang)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto& bucket = buckets_[static_cast<size_t>(lang)];
    bucket.index.clear();
    bucket.items.clear();
}

void LruCache::clear_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& bucket : buckets_) {
        bucket.index.clear();
        bucket.items.clear();
    }
}

size_t LruCache::size(bime_lang_t lang) const {
    if (!is_cacheable_lang(lang)) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return buckets_[static_cast<size_t>(lang)].items.size();
}

}  // namespace bime
