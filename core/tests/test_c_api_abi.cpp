#include "nmt_backend.hpp"
#include "sqlite3.h"
#include "translator_c_api.h"
#include "translator_core.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_temp_assets(const std::string& name) {
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path root = fs::temp_directory_path() / ("bime_capi_" + name + "_" + std::to_string(ts));
    fs::create_directories(root / "dicts");
    fs::create_directories(root / "models");
    return root;
}

void write_mini_dict(const fs::path& db_path, const char* word, const char* trans) {
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(db_path.u8string().c_str(), &db), SQLITE_OK);
    const char* ddl =
        "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
        "CREATE TABLE entries (word_zh TEXT PRIMARY KEY, commit_text TEXT NOT NULL, "
        "alt_text TEXT DEFAULT NULL, freq INTEGER NOT NULL DEFAULT 0) WITHOUT ROWID;";
    ASSERT_EQ(sqlite3_exec(db, ddl, nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "INSERT INTO entries(word_zh, commit_text) VALUES(?1, ?2);", -1, &stmt, nullptr), SQLITE_OK);
    sqlite3_bind_text(stmt, 1, word, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, trans, -1, SQLITE_STATIC);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

class SlowMockBackend final : public bime::INmtBackend {
public:
    int sleep_ms = 0;
    bool init(const std::string&, const std::string&, std::string*) override { return true; }
    bool ensure_loaded(bime_lang_t, std::string*) override { loaded_ = true; return true; }
    void on_language_changed(bime_lang_t) override {}
    void unload_all() override { loaded_ = false; }
    bool is_loaded() const override { return loaded_; }
    bool translate_batch(bime_lang_t,
                         const std::vector<std::string>& inputs,
                         std::vector<std::string>& outputs,
                         std::string*) override {
        loaded_ = true;
        if (sleep_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
        }
        outputs.assign(inputs.size(), "ok");
        return true;
    }

private:
    bool loaded_ = false;
};

}  // namespace

TEST(CApiAbiTest, InvalidArgumentsAndSafeFree) {
    bime_handle_t* handle = nullptr;
    EXPECT_EQ(bime_create(nullptr, nullptr, nullptr, &handle), BIME_ERR_INVALID_ARG);

    bime_init_config_t bad_cfg{};
    bad_cfg.assets_root_utf8 = nullptr;
    EXPECT_EQ(bime_create(&bad_cfg, nullptr, nullptr, &handle), BIME_ERR_INVALID_ARG);

    EXPECT_EQ(bime_switch_language(nullptr, BIME_LANG_EN), BIME_ERR_INVALID_ARG);
    EXPECT_EQ(bime_get_language(nullptr), BIME_LANG_OFF);

    bime_batch_result_t* res = nullptr;
    const char* cands[] = {"战斗"};
    EXPECT_EQ(bime_lookup_dict_batch(nullptr, 1, cands, 1, &res), BIME_ERR_INVALID_ARG);
    EXPECT_EQ(bime_translate_async(nullptr, 1, cands, 1), BIME_ERR_INVALID_ARG);
    EXPECT_EQ(bime_translate_sync(nullptr, "战斗", 100, &res), BIME_ERR_INVALID_ARG);

    bime_free_result(nullptr);
    bime_destroy(nullptr);
    bime_notify_idle_tick(nullptr);
}

TEST(CApiAbiTest, FullLifecycleDictBatchAndLanguageSwitch) {
    const fs::path root = make_temp_assets("lifecycle");
    write_mini_dict(root / "dicts" / "dict_en.db", "战斗", "fight");
    write_mini_dict(root / "dicts" / "dict_fr.db", "战斗", "combat");

    bime_init_config_t cfg{};
    const std::string root_str = root.u8string();
    cfg.assets_root_utf8 = root_str.c_str();
    cfg.model_manifest_utf8 = "models/manifest.json";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 150;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 256;

    bime_handle_t* handle = nullptr;
    ASSERT_EQ(bime_create(&cfg, nullptr, nullptr, &handle), BIME_OK);
    ASSERT_NE(handle, nullptr);
    EXPECT_EQ(bime_get_language(handle), BIME_LANG_EN);

    const char* cands[2] = {"战斗", "未收录长词"};
    bime_batch_result_t* res = nullptr;
    ASSERT_EQ(bime_lookup_dict_batch(handle, 42, cands, 2, &res), BIME_OK);
    ASSERT_NE(res, nullptr);
    EXPECT_EQ(res->seq_id, 42u);
    EXPECT_EQ(res->lang, BIME_LANG_EN);
    EXPECT_EQ(res->count, 2u);
    EXPECT_STREQ(res->items[0].text_utf8, "fight");
    EXPECT_EQ(res->items[0].source, BIME_SRC_DICT);
    EXPECT_EQ(res->items[1].text_utf8, nullptr);
    EXPECT_EQ(res->items[1].source, BIME_SRC_NONE);
    bime_free_result(res);

    // Hot-switch to FR
    ASSERT_EQ(bime_switch_language(handle, BIME_LANG_FR), BIME_OK);
    EXPECT_EQ(bime_get_language(handle), BIME_LANG_FR);
    ASSERT_EQ(bime_lookup_dict_batch(handle, 43, cands, 2, &res), BIME_OK);
    EXPECT_EQ(res->lang, BIME_LANG_FR);
    EXPECT_STREQ(res->items[0].text_utf8, "combat");
    bime_free_result(res);

    // Invalid language enum
    EXPECT_EQ(bime_switch_language(handle, static_cast<bime_lang_t>(42)), BIME_ERR_INVALID_ARG);
    EXPECT_EQ(bime_get_language(handle), BIME_LANG_FR);

    // Sync fast-path with OFF returns BIME_ERR_MODEL_UNLOADED
    ASSERT_EQ(bime_switch_language(handle, BIME_LANG_OFF), BIME_OK);
    EXPECT_EQ(bime_translate_sync(handle, "战斗", 400, &res), BIME_ERR_MODEL_UNLOADED);
    EXPECT_EQ(res, nullptr);

    bime_destroy(handle);
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(CApiAbiTest, SyncFastPathBoundedTimeout) {
    auto backend = std::make_unique<SlowMockBackend>();
    backend->sleep_ms = 250;

    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 150;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 64;

    bime::TranslatorCore core(cfg, nullptr, nullptr, std::move(backend));
    ASSERT_TRUE(core.init(cfg));

    bime_batch_result_t* res = nullptr;
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(core.translate_sync("我想去吃火锅", 40, &res), BIME_ERR_TIMEOUT);
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_EQ(res, nullptr);
    EXPECT_GE(elapsed_ms, 30);
    EXPECT_LT(elapsed_ms, 180);

    // Wait for slow worker task to finish, then verify fast-path succeeds with larger timeout
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    EXPECT_EQ(core.translate_sync("明天下午三点开会", 400, &res), BIME_OK);
    ASSERT_NE(res, nullptr);
    EXPECT_STREQ(res->items[0].text_utf8, "ok");
    EXPECT_EQ(res->items[0].source, BIME_SRC_NMT);
    bime::TranslatorCore::free_result(res);
}
