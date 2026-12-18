#include "dict_store.hpp"

#include "sqlite3.h"

#include <cstring>

namespace bime {

DictStore::~DictStore() {
    close();
}

bool DictStore::open(const std::string& db_path_utf8, std::string* err_msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lookup_stmt_) {
        sqlite3_finalize(lookup_stmt_);
        lookup_stmt_ = nullptr;
    }
    if (db_) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }

    if (db_path_utf8.empty()) {
        if (err_msg) *err_msg = "Empty dictionary path";
        return false;
    }

    sqlite3* new_db = nullptr;
    const int rc = sqlite3_open_v2(
        db_path_utf8.c_str(),
        &new_db,
        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX,
        nullptr);
    if (rc != SQLITE_OK) {
        if (err_msg) {
            *err_msg = new_db ? sqlite3_errmsg(new_db) : sqlite3_errstr(rc);
        }
        if (new_db) {
            sqlite3_close_v2(new_db);
        }
        return false;
    }

    // Best-effort read-only mmap + 4 MB page cache for sub-millisecond WITHOUT ROWID lookups.
    char* pragma_err = nullptr;
    const int pragma_rc = sqlite3_exec(
        new_db,
        "PRAGMA mmap_size = 67108864;"
        "PRAGMA cache_size = -4096;"
        "PRAGMA temp_store = MEMORY;"
        "PRAGMA query_only = ON;",
        nullptr,
        nullptr,
        &pragma_err);
    if (pragma_rc != SQLITE_OK && pragma_err) {
        sqlite3_free(pragma_err);
    }

    sqlite3_stmt* stmt = nullptr;
    const char* sql = "SELECT commit_text FROM entries WHERE word_zh = ?1 LIMIT 1;";
    const int prep_rc = sqlite3_prepare_v3(
        new_db, sql, -1, SQLITE_PREPARE_PERSISTENT, &stmt, nullptr);
    if (prep_rc != SQLITE_OK) {
        if (err_msg) {
            *err_msg = sqlite3_errmsg(new_db);
        }
        sqlite3_close_v2(new_db);
        return false;
    }

    db_ = new_db;
    lookup_stmt_ = stmt;
    return true;
}

void DictStore::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (lookup_stmt_) {
        sqlite3_finalize(lookup_stmt_);
        lookup_stmt_ = nullptr;
    }
    if (db_) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
}

bool DictStore::is_open() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return db_ != nullptr && lookup_stmt_ != nullptr;
}

std::optional<std::string> DictStore::lookup_locked(const char* word_zh_utf8) const {
    if (!db_ || !lookup_stmt_ || !word_zh_utf8 || word_zh_utf8[0] == '\0') {
        return std::nullopt;
    }

    const int len = static_cast<int>(std::strlen(word_zh_utf8));
    if (sqlite3_bind_text(lookup_stmt_, 1, word_zh_utf8, len, SQLITE_STATIC) != SQLITE_OK) {
        sqlite3_reset(lookup_stmt_);
        return std::nullopt;
    }

    std::optional<std::string> result;
    const int step_rc = sqlite3_step(lookup_stmt_);
    if (step_rc == SQLITE_ROW) {
        const unsigned char* txt = sqlite3_column_text(lookup_stmt_, 0);
        const int bytes = sqlite3_column_bytes(lookup_stmt_, 0);
        if (txt && bytes > 0) {
            result.emplace(reinterpret_cast<const char*>(txt), static_cast<size_t>(bytes));
        }
    }

    sqlite3_reset(lookup_stmt_);
    return result;
}

std::optional<std::string> DictStore::lookup(const char* word_zh_utf8) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lookup_locked(word_zh_utf8);
}

std::vector<std::optional<std::string>> DictStore::lookup_batch(
    const char* const* words_zh_utf8,
    size_t count) const {
    std::vector<std::optional<std::string>> results(count);
    if (count == 0 || !words_zh_utf8) {
        return results;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_ || !lookup_stmt_) {
        return results;
    }

    for (size_t i = 0; i < count; ++i) {
        results[i] = lookup_locked(words_zh_utf8[i]);
    }
    return results;
}

}  // namespace bime
