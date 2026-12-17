#include "dict_store.hpp"
#include "language_manager.hpp"
#include "sqlite3.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path create_temp_dir(const std::string& suffix) {
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path dir = fs::temp_directory_path() / ("bime_test_dict_" + suffix + "_" + std::to_string(ts));
    fs::create_directories(dir);
    return dir;
}

void build_test_dict_db(const fs::path& db_path,
                        const std::vector<std::pair<std::string, std::string>>& entries) {
    std::error_code ec;
    fs::remove(db_path, ec);

    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(db_path.u8string().c_str(), &db), SQLITE_OK);

    const char* ddl =
        "PRAGMA page_size = 4096;"
        "PRAGMA journal_mode = OFF;"
        "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
        "CREATE TABLE entries ("
        "  word_zh TEXT PRIMARY KEY,"
        "  commit_text TEXT NOT NULL,"
        "  alt_text TEXT DEFAULT NULL,"
        "  freq INTEGER NOT NULL DEFAULT 0"
        ") WITHOUT ROWID;";
    char* err = nullptr;
    ASSERT_EQ(sqlite3_exec(db, ddl, nullptr, nullptr, &err), SQLITE_OK) << (err ? err : "");

    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(
                  db,
                  "INSERT INTO entries(word_zh, commit_text, freq) VALUES(?1, ?2, 100);",
                  -1,
                  &stmt,
                  nullptr),
              SQLITE_OK);

    for (const auto& kv : entries) {
        sqlite3_reset(stmt);
        sqlite3_bind_text(stmt, 1, kv.first.c_str(), static_cast<int>(kv.first.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, kv.second.c_str(), static_cast<int>(kv.second.size()), SQLITE_TRANSIENT);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
    }

    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

}  // namespace

TEST(DictStoreTest, BatchLookupAccuracyAndSubMillisecondLatency) {
    const fs::path dir = create_temp_dir("batch");
    const fs::path db_path = dir / "dict_en.db";
    build_test_dict_db(db_path, {
        {"战斗", "fight"},
        {"战痘", "fight acne"},
        {"颤抖", "tremble"},
        {"栈道", "plank road"},
    });

    bime::DictStore store;
    std::string err;
    ASSERT_TRUE(store.open(db_path.u8string(), &err)) << err;
    ASSERT_TRUE(store.is_open());

    const char* candidates[5] = {"战斗", "战痘", "颤抖", "栈道", "占都"};
    const auto hits = store.lookup_batch(candidates, 5);
    ASSERT_EQ(hits.size(), 5u);
    EXPECT_EQ(hits[0], "fight");
    EXPECT_EQ(hits[1], "fight acne");
    EXPECT_EQ(hits[2], "tremble");
    EXPECT_EQ(hits[3], "plank road");
    EXPECT_FALSE(hits[4].has_value());

    // Empty and null edge cases
    EXPECT_FALSE(store.lookup("").has_value());
    EXPECT_FALSE(store.lookup(nullptr).has_value());

    // Warmup
    for (int i = 0; i < 50; ++i) {
        (void)store.lookup_batch(candidates, 5);
    }

    // Benchmark 1000 batches of 5 candidates -> average must be < 1.0 ms
    const int kIters = 1000;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < kIters; ++i) {
        auto res = store.lookup_batch(candidates, 5);
        ASSERT_EQ(res.size(), 5u);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double avg_ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(kIters);
    EXPECT_LT(avg_ms, 1.0) << "Average 5-word DictStore batch lookup exceeded 1ms SLA: " << avg_ms;

    store.close();
    EXPECT_FALSE(store.is_open());

    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(LanguageManagerTest, SingleActiveHandleHotSwitchAndEpochBump) {
    const fs::path root = create_temp_dir("langmgr");
    const fs::path dicts_dir = root / "dicts";
    fs::create_directories(dicts_dir);
    build_test_dict_db(dicts_dir / "dict_en.db", {{"战斗", "fight"}});
    build_test_dict_db(dicts_dir / "dict_ja.db", {{"战斗", "戦闘"}});

    bime::LanguageManager mgr(root.u8string());
    EXPECT_EQ(mgr.active_lang(), BIME_LANG_OFF);
    EXPECT_FALSE(mgr.is_dict_open());

    const uint64_t seq0 = mgr.epoch_seq();
    EXPECT_EQ(mgr.switch_language(BIME_LANG_EN), BIME_OK);
    EXPECT_EQ(mgr.active_lang(), BIME_LANG_EN);
    EXPECT_TRUE(mgr.is_dict_open());
    EXPECT_GT(mgr.epoch_seq(), seq0);
    EXPECT_EQ(mgr.lookup_dict("战斗"), "fight");

    const uint64_t seq1 = mgr.epoch_seq();
    EXPECT_EQ(mgr.switch_language(BIME_LANG_JA), BIME_OK);
    EXPECT_EQ(mgr.active_lang(), BIME_LANG_JA);
    EXPECT_TRUE(mgr.is_dict_open());
    EXPECT_GT(mgr.epoch_seq(), seq1);
    EXPECT_EQ(mgr.lookup_dict("战斗"), "戦闘");

    EXPECT_EQ(mgr.switch_language(BIME_LANG_OFF), BIME_OK);
    EXPECT_EQ(mgr.active_lang(), BIME_LANG_OFF);
    EXPECT_FALSE(mgr.is_dict_open());
    EXPECT_FALSE(mgr.lookup_dict("战斗").has_value());

    EXPECT_EQ(mgr.switch_language(static_cast<bime_lang_t>(99)), BIME_ERR_INVALID_ARG);

    std::error_code ec;
    fs::remove_all(root, ec);
}
