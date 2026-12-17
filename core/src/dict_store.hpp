#pragma once

#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace bime {

class DictStore {
public:
    DictStore() = default;
    ~DictStore();

    DictStore(const DictStore&) = delete;
    DictStore& operator=(const DictStore&) = delete;

    bool open(const std::string& db_path_utf8, std::string* err_msg = nullptr);
    void close();
    bool is_open() const;

    std::optional<std::string> lookup(const char* word_zh_utf8) const;
    std::vector<std::optional<std::string>> lookup_batch(
        const char* const* words_zh_utf8,
        size_t count) const;

private:
    std::optional<std::string> lookup_locked(const char* word_zh_utf8) const;

    mutable std::mutex mutex_;
    sqlite3* db_ = nullptr;
    sqlite3_stmt* lookup_stmt_ = nullptr;
};

}  // namespace bime
