#include "ct2_backend.hpp"
#include "nmt_backend.hpp"
#include "sqlite3.h"
#include "translator_c_api.h"
#include "translator_core.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

class CountingMockBackend final : public bime::INmtBackend {
public:
    std::atomic<int> load_count{0};
    std::atomic<int> unload_count{0};

    bool init(const std::string&, const std::string&, std::string*) override { return true; }

    bool ensure_loaded(bime_lang_t, std::string*) override {
        if (!loaded_) {
            loaded_ = true;
            ++load_count;
        }
        return true;
    }

    void on_language_changed(bime_lang_t new_lang) override {
        if (new_lang == BIME_LANG_OFF && loaded_) {
            loaded_ = false;
            ++unload_count;
        }
    }

    void unload_all() override {
        if (loaded_) {
            loaded_ = false;
            ++unload_count;
        }
    }

    bool is_loaded() const override { return loaded_; }

    bool translate_batch(bime_lang_t,
                         const std::vector<std::string>& inputs,
                         std::vector<std::string>& outputs,
                         std::string* err) override {
        ensure_loaded(BIME_LANG_EN, err);
        outputs.clear();
        for (const auto& s : inputs) {
            outputs.push_back("tr:" + s);
        }
        return true;
    }

private:
    std::atomic<bool> loaded_{false};
};

}  // namespace

TEST(NmtBackendMockTest, IdleUnloadAndLazyReloadWithClockInjection) {
    auto now = std::make_shared<bime::TranslatorCore::TimePoint>(
        bime::TranslatorCore::Clock::now());

    auto backend = std::make_unique<CountingMockBackend>();
    auto* backend_ptr = backend.get();

    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 50;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 64;

    bime::TranslatorCore core(
        cfg,
        nullptr,
        nullptr,
        std::move(backend),
        [now]() { return *now; });
    ASSERT_TRUE(core.init(cfg));

    EXPECT_FALSE(core.is_nmt_loaded());

    // First sync translation triggers lazy load
    bime_batch_result_t* res = nullptr;
    ASSERT_EQ(core.translate_sync("我想去吃火锅", 400, &res), BIME_OK);
    ASSERT_NE(res, nullptr);
    EXPECT_STREQ(res->items[0].text_utf8, "tr:我想去吃火锅");
    bime::TranslatorCore::free_result(res);
    EXPECT_TRUE(core.is_nmt_loaded());
    EXPECT_EQ(backend_ptr->load_count.load(), 1);

    // 5 minutes idle -> must stay loaded
    *now += std::chrono::minutes(5);
    core.notify_idle_tick();
    EXPECT_TRUE(core.is_nmt_loaded());
    EXPECT_EQ(backend_ptr->unload_count.load(), 0);

    // 10+ minutes idle -> must unload
    *now += std::chrono::minutes(6);
    core.notify_idle_tick();
    EXPECT_FALSE(core.is_nmt_loaded());
    EXPECT_EQ(backend_ptr->unload_count.load(), 1);

    // New translation on uncached sentence must lazy-reload automatically
    ASSERT_EQ(core.translate_sync("人工智能正在改变世界", 400, &res), BIME_OK);
    ASSERT_NE(res, nullptr);
    EXPECT_STREQ(res->items[0].text_utf8, "tr:人工智能正在改变世界");
    bime::TranslatorCore::free_result(res);
    EXPECT_TRUE(core.is_nmt_loaded());
    EXPECT_EQ(backend_ptr->load_count.load(), 2);
}

TEST(NmtBackendMockTest, ZeroIdleMinutesUnloadsImmediatelyOnTick) {
    auto backend = std::make_unique<CountingMockBackend>();
    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.idle_unload_minutes = 0;

    bime::TranslatorCore core(cfg, nullptr, nullptr, std::move(backend));
    ASSERT_TRUE(core.init(cfg));

    bime_batch_result_t* res = nullptr;
    ASSERT_EQ(core.translate_sync("明天下午三点开会", 400, &res), BIME_OK);
    bime::TranslatorCore::free_result(res);
    EXPECT_TRUE(core.is_nmt_loaded());

    core.notify_idle_tick();
    EXPECT_FALSE(core.is_nmt_loaded());
}

TEST(NmtBackendRealCt2Test, CandidateCHybridMarianInt8SmokeTest) {
    const fs::path assets_root = fs::path(BIME_REPO_ROOT) / "assets";
    const fs::path manifest_path = assets_root / "models" / "manifest.json";
    if (!fs::exists(manifest_path)) {
        GTEST_SKIP() << "Manifest not found at " << manifest_path.string();
    }

    bime::Ct2Backend backend;
    std::string err;
    ASSERT_TRUE(backend.init(assets_root.u8string(), "models/manifest.json", &err)) << err;

    const std::vector<std::string> inputs = {"我想去吃火锅", "人工智能正在改变世界"};
    std::vector<std::string> outputs;

    // EN (1-hop)
    ASSERT_TRUE(backend.translate_batch(BIME_LANG_EN, inputs, outputs, &err)) << err;
    ASSERT_EQ(outputs.size(), 2u);
    EXPECT_FALSE(outputs[0].empty());
    EXPECT_FALSE(outputs[1].empty());
    EXPECT_TRUE(backend.is_loaded());

    // FR (2-hop pivot: zh-en -> en-fr)
    backend.on_language_changed(BIME_LANG_FR);
    ASSERT_TRUE(backend.translate_batch(BIME_LANG_FR, inputs, outputs, &err)) << err;
    ASSERT_EQ(outputs.size(), 2u);
    EXPECT_FALSE(outputs[0].empty());
    EXPECT_FALSE(outputs[1].empty());

    // JA (1-hop, unloads zh-en and en-fr)
    backend.on_language_changed(BIME_LANG_JA);
    ASSERT_TRUE(backend.translate_batch(BIME_LANG_JA, inputs, outputs, &err)) << err;
    ASSERT_EQ(outputs.size(), 2u);
    EXPECT_FALSE(outputs[0].empty());
    EXPECT_FALSE(outputs[1].empty());

    // KO (2-hop pivot: zh-en -> en-ko)
    backend.on_language_changed(BIME_LANG_KO);
    ASSERT_TRUE(backend.translate_batch(BIME_LANG_KO, inputs, outputs, &err)) << err;
    ASSERT_EQ(outputs.size(), 2u);
    EXPECT_FALSE(outputs[0].empty());
    EXPECT_FALSE(outputs[1].empty());

    // Idle unload and lazy reload
    backend.unload_all();
    EXPECT_FALSE(backend.is_loaded());
    ASSERT_TRUE(backend.translate_batch(BIME_LANG_EN, {"明天下午三点开会"}, outputs, &err)) << err;
    ASSERT_EQ(outputs.size(), 1u);
    EXPECT_FALSE(outputs[0].empty());
    EXPECT_TRUE(backend.is_loaded());

    // Batch deduplication on real backend
    const std::vector<std::string> dup_inputs = {"我想去吃火锅", "不好意思打扰一下", "我想去吃火锅"};
    ASSERT_TRUE(backend.translate_batch(BIME_LANG_EN, dup_inputs, outputs, &err)) << err;
    ASSERT_EQ(outputs.size(), 3u);
    EXPECT_EQ(outputs[0], outputs[2]);
    EXPECT_EQ(outputs[1], "Excuse me");
}

TEST(NmtBackendOptimizationTest, DynamicMaxDecodingLengthScaling) {
    // 2-char CJK -> min floor 16
    EXPECT_EQ(bime::Ct2Backend::compute_dynamic_max_length({"占都"}, {{"▁占", "都", "</s>"}}, 64), 16u);
    // 6-char CJK -> 6*3 + 8 = 26
    EXPECT_EQ(bime::Ct2Backend::compute_dynamic_max_length({"我想去吃火锅"}, {{"a", "b", "c", "</s>"}}, 64), 26u);
    // 10-char CJK -> 10*3 + 8 = 38
    EXPECT_EQ(bime::Ct2Backend::compute_dynamic_max_length({"人工智能正在改变世界"}, {{"a", "</s>"}}, 64), 38u);
    // Long CJK -> capped at max_cap (64)
    EXPECT_EQ(
        bime::Ct2Backend::compute_dynamic_max_length(
            {"这是一段超过二十个汉字的长句用来验证最大解码长度限制是否生效"},
            {{"a", "</s>"}},
            64),
        64u);
    // ASCII/English pivot hop uses SentencePiece token count (excluding </s>)
    EXPECT_EQ(
        bime::Ct2Backend::compute_dynamic_max_length(
            {"Artificial intelligence is changing the world."},
            {{"▁Artificial", "▁intelligence", "▁is", "▁changing", "▁the", "▁world", ".", "</s>"}},
            64),
        29u);
}

TEST(NmtBackendOptimizationTest, SmartPostProcessingCleansArtifactsAndPreservesMeaning) {
    // Extra spaces before punctuation & repeated whitespace
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "你好世界", "  Hello   ,   world  !  "),
        "Hello, world!");
    // English contraction spacing
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "明天三点开会", "We 'll meet at 3:00 p.m."),
        "We'll meet at 3:00 p.m.");
    // Stray leading dash + wrapping quotes + trailing period on <=3-word phrase
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "机器学习", " - \"Machine   learning . \" "),
        "Machine learning");
    // Preserve quotes when source explicitly has quotes
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "“机器学习”", "\"Machine learning\""),
        "\"Machine learning\"");
    // Short <=3-word phrase strips trailing period when source has no punctuation
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "不好意思打扰一下", "Excuse me."),
        "Excuse me");
    // Preserve trailing period when source ends with sentence punctuation
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "谢谢。", "Thank you."),
        "Thank you.");
    // Preserve trailing period on >3-word sentences & ellipses & abbreviations
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "人工智能正在改变世界", "Artificial intelligence is changing the world."),
        "Artificial intelligence is changing the world.");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "等一下", "Wait..."),
        "Wait...");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "下午三点", "3:00 p.m."),
        "3:00 p.m.");
    // French elision spacing & typography
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_FR, "人工智能很棒", "L ' intelligence artificielle , c ' est bien !"),
        "L'intelligence artificielle, c'est bien !");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_FR, "不好意思", "Excusez-moi."),
        "Excusez-moi");
    // Japanese CJK stray space removal & short trailing period strip
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_JA, "我想去吃火锅", "鍋 食べたい。"),
        "鍋食べたい");
}

TEST(NmtBackendOptimizationTest, MixedCnEnTokenPreservationAndSentenceCapitalization) {
    // Restore exact casing & rejoin split CamelCase tech tokens from mixed CN/EN source
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "我用Python写代码", "i write code in python."),
        "I write code in Python.");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "我在VSCode里写代码", "i 'm writing code in vs code."),
        "I'm writing code in VSCode.");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "用GitHub管理项目", "manage projects with git hub"),
        "Manage projects with GitHub");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "用ChatGPT写文章", "write articles with chat gpt"),
        "Write articles with ChatGPT");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "AI正在改变世界", "ai is changing the world."),
        "AI is changing the world.");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "调用API接口", "call api interface"),
        "call API interface");

    // Preserve intentional lowercase-leading camelCase identifiers at sentence start
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "我喜欢iPhone", "iphone is very easy to use."),
        "iPhone is very easy to use.");

    // Short 1-3 word dictionary/noun/verb phrases stay natural lowercase
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "开始", "start"),
        "start");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "战斗", "fight"),
        "fight");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "火锅", "hotpot."),
        "hotpot");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "栈道", "plank road."),
        "plank road");

    // Multi-word English sentences (>=4 words), pronoun "I", and multi-sentence capitalization
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "我爱你", "i love you."),
        "I love you");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "今天天气很好我想出去玩", "the weather is nice today. i want to go out."),
        "The weather is nice today. I want to go out.");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_EN, "用GitHub和VSCode写Python", "use github,vscode (python)code and 1,000 tests"),
        "Use GitHub, VSCode (Python) code and 1,000 tests");

    // French: preserve "j'ai" elision (do NOT turn into "j'AI") while restoring standalone "AI"
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_FR, "我用AI写代码", "j ' ai écrit du code avec ai ."),
        "J'ai écrit du code avec AI.");

    // Japanese: strip awkward spaces between ASCII tokens & Japanese particles/kana while keeping ASCII-ASCII spaces
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_JA, "我用Python写代码", "python でコードを書く"),
        "Pythonでコードを書く");
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_JA, "Visual Studio很好用", "Visual Studio は便利です"),
        "Visual Studioは便利です");

    // Korean: restore Latin token casing and preserve Korean word spacing
    EXPECT_EQ(
        bime::Ct2Backend::post_process_output(BIME_LANG_KO, "我用Python写代码", "저는 python으로 코드를 작성합니다 ."),
        "저는 Python으로 코드를 작성합니다.");
}

TEST(NmtBackendOptimizationTest, GracefulMissingModelFallbackKeepsTier1Working) {
    const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path root = fs::temp_directory_path() / ("bime_slim_missing_" + std::to_string(ts));
    fs::create_directories(root / "dicts");
    fs::create_directories(root / "models");

    // Create a minimal dict_ja.db so Tier 1 works at <1ms even though JA NMT model is absent
    {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open((root / "dicts" / "dict_ja.db").u8string().c_str(), &db), SQLITE_OK);
        const char* ddl =
            "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;"
            "CREATE TABLE entries (word_zh TEXT PRIMARY KEY, commit_text TEXT NOT NULL, "
            "alt_text TEXT DEFAULT NULL, freq INTEGER NOT NULL DEFAULT 0) WITHOUT ROWID;";
        ASSERT_EQ(sqlite3_exec(db, ddl, nullptr, nullptr, nullptr), SQLITE_OK);
        sqlite3_stmt* stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db, "INSERT INTO entries(word_zh, commit_text) VALUES(?1, ?2);", -1, &stmt, nullptr), SQLITE_OK);
        sqlite3_bind_text(stmt, 1, "战斗", -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 2, "戦闘", -1, SQLITE_STATIC);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
        sqlite3_finalize(stmt);
        sqlite3_close(db);
    }

    // Manifest referencing missing opus-mt-tc-big-zh-ja-int8 directory (slim installer scenario)
    {
        std::ofstream ofs(root / "models" / "manifest.json");
        ofs << R"({
          "schema_version": 2,
          "backend": "ctranslate2",
          "beam_size": 2,
          "intra_threads": 4,
          "max_decoding_length": 64,
          "models": {
            "zh-ja": {
              "model_id": "opus-mt-tc-big-zh-ja-int8",
              "arch": "marian",
              "model_dir": "opus-mt-tc-big-zh-ja-int8",
              "source_spm": "opus-mt-tc-big-zh-ja-int8/source.spm",
              "target_spm": "opus-mt-tc-big-zh-ja-int8/target.spm"
            }
          },
          "routes": {
            "JA": ["zh-ja"]
          }
        })";
    }

    // Direct Ct2Backend check: graceful empty output, no crash
    {
        bime::Ct2Backend backend;
        std::string err;
        ASSERT_TRUE(backend.init(root.u8string(), "models/manifest.json", &err)) << err;
        EXPECT_FALSE(backend.is_language_available(BIME_LANG_JA));
        std::vector<std::string> outputs;
        ASSERT_TRUE(backend.translate_batch(BIME_LANG_JA, {"我想去吃火锅"}, outputs, &err)) << err;
        ASSERT_EQ(outputs.size(), 1u);
        EXPECT_TRUE(outputs[0].empty());
    }

    // Full TranslatorCore check: Tier 1 dict works at <1ms, sync & async gracefully fall back
    struct AsyncCap {
        std::mutex mtx;
        std::condition_variable cv;
        bool received = false;
        std::vector<std::string> texts;
        std::vector<uint8_t> sources;
    } cap;

    auto cb = [](bime_batch_result_t* res, void* ud) {
        auto* c = static_cast<AsyncCap*>(ud);
        {
            std::lock_guard<std::mutex> lock(c->mtx);
            for (size_t i = 0; i < res->count; ++i) {
                c->texts.emplace_back(res->items[i].text_utf8 ? res->items[i].text_utf8 : "");
                c->sources.push_back(res->items[i].source);
            }
            c->received = true;
        }
        bime_free_result(res);
        c->cv.notify_all();
    };

    const std::string root_str = root.u8string();
    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = root_str.c_str();
    cfg.model_manifest_utf8 = "models/manifest.json";
    cfg.initial_lang = BIME_LANG_JA;
    cfg.debounce_ms = 75;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 256;

    bime::TranslatorCore core(cfg, cb, &cap);
    ASSERT_TRUE(core.init(cfg));

    // Tier 1 lookup returns dict hit cleanly
    const char* cands[] = {"战斗", "我想去吃火锅"};
    bime_batch_result_t* res = nullptr;
    ASSERT_EQ(core.lookup_dict_batch(1, cands, 2, &res), BIME_OK);
    ASSERT_NE(res, nullptr);
    EXPECT_STREQ(res->items[0].text_utf8, "戦闘");
    EXPECT_EQ(res->items[0].source, BIME_SRC_DICT);
    EXPECT_EQ(res->items[1].text_utf8, nullptr);
    bime::TranslatorCore::free_result(res);

    // Sync OOV returns BIME_OK with empty fallback immediately (no timeout, no error)
    ASSERT_EQ(core.translate_sync("我想去吃火锅", 400, &res), BIME_OK);
    ASSERT_NE(res, nullptr);
    EXPECT_EQ(res->items[0].text_utf8, nullptr);
    EXPECT_EQ(res->items[0].source, BIME_SRC_NONE);
    bime::TranslatorCore::free_result(res);

    // Async returns BIME_OK and invokes callback with Tier 1 hit + empty OOV fallback immediately
    ASSERT_EQ(core.translate_async(2, cands, 2), BIME_OK);
    {
        std::unique_lock<std::mutex> lock(cap.mtx);
        ASSERT_TRUE(cap.cv.wait_for(lock, std::chrono::seconds(1), [&cap]() { return cap.received; }));
        ASSERT_EQ(cap.texts.size(), 2u);
        EXPECT_EQ(cap.texts[0], "戦闘");
        EXPECT_EQ(cap.sources[0], BIME_SRC_DICT);
        EXPECT_EQ(cap.texts[1], "");
        EXPECT_EQ(cap.sources[1], BIME_SRC_NONE);
    }

    std::error_code ec;
    fs::remove_all(root, ec);
}
