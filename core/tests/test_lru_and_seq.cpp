#include "lru_cache.hpp"
#include "nmt_backend.hpp"
#include "translator_core.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

class MockSeqBackend final : public bime::INmtBackend {
public:
    int delay_ms = 0;
    std::atomic<int> batch_calls{0};
    std::mutex log_mutex;
    std::vector<std::vector<std::string>> recorded_inputs;

    bool init(const std::string&, const std::string&, std::string*) override {
        return true;
    }

    bool ensure_loaded(bime_lang_t, std::string*) override {
        loaded_ = true;
        return true;
    }

    void on_language_changed(bime_lang_t new_lang) override {
        if (new_lang == BIME_LANG_OFF) {
            loaded_ = false;
        }
    }

    void unload_all() override {
        loaded_ = false;
    }

    bool is_loaded() const override {
        return loaded_;
    }

    bool translate_batch(bime_lang_t lang,
                         const std::vector<std::string>& inputs_utf8,
                         std::vector<std::string>& outputs_utf8,
                         std::string*) override {
        loaded_ = true;
        ++batch_calls;
        {
            std::lock_guard<std::mutex> lock(log_mutex);
            recorded_inputs.push_back(inputs_utf8);
        }
        if (delay_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        }
        outputs_utf8.clear();
        for (const auto& s : inputs_utf8) {
            outputs_utf8.push_back("nmt_" + std::to_string(static_cast<int>(lang)) + "_" + s);
        }
        return true;
    }

private:
    std::atomic<bool> loaded_{false};
};

}  // namespace

TEST(LruCacheTest, EvictionPerLanguageIsolationAndConcurrency) {
    bime::LruCache cache(2);
    cache.put(BIME_LANG_EN, "a", "A");
    cache.put(BIME_LANG_EN, "b", "B");
    EXPECT_EQ(cache.get(BIME_LANG_EN, "a"), "A");  // "a" becomes MRU, "b" is LRU
    cache.put(BIME_LANG_EN, "c", "C");             // evicts "b"
    EXPECT_FALSE(cache.get(BIME_LANG_EN, "b").has_value());
    EXPECT_EQ(cache.get(BIME_LANG_EN, "a"), "A");
    EXPECT_EQ(cache.get(BIME_LANG_EN, "c"), "C");

    // Different language bucket is isolated
    cache.put(BIME_LANG_JA, "b", "B_JA");
    EXPECT_EQ(cache.get(BIME_LANG_JA, "b"), "B_JA");
    EXPECT_FALSE(cache.get(BIME_LANG_EN, "b").has_value());

    // Zero-allocation string_view get_into fast-path
    std::string out_buf;
    EXPECT_TRUE(cache.get_into(BIME_LANG_JA, "b", out_buf));
    EXPECT_EQ(out_buf, "B_JA");
    EXPECT_FALSE(cache.get_into(BIME_LANG_EN, "missing", out_buf));

    // Multi-threaded stress
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&cache, t]() {
            for (int i = 0; i < 200; ++i) {
                const std::string k = "k_" + std::to_string((t * 17 + i) % 5);
                cache.put(BIME_LANG_KO, k, "v_" + std::to_string(i));
                (void)cache.get(BIME_LANG_KO, k);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
    EXPECT_LE(cache.size(BIME_LANG_KO), 2u);
}

TEST(TranslatorCoreSeqTest, LatestWinsDebounceAndSingleCharOovFilter) {
    struct CallbackCapture {
        std::mutex mtx;
        std::condition_variable cv;
        std::vector<uint64_t> seq_ids;
        std::vector<std::string> texts;
        std::vector<uint8_t> sources;
    } cap;

    auto cb = [](bime_batch_result_t* res, void* user_data) {
        auto* c = static_cast<CallbackCapture*>(user_data);
        {
            std::lock_guard<std::mutex> lock(c->mtx);
            c->seq_ids.push_back(res->seq_id);
            for (size_t i = 0; i < res->count; ++i) {
                c->texts.emplace_back(res->items[i].text_utf8 ? res->items[i].text_utf8 : "");
                c->sources.push_back(res->items[i].source);
            }
        }
        bime_free_result(res);
        c->cv.notify_all();
    };

    auto backend = std::make_unique<MockSeqBackend>();
    auto* backend_ptr = backend.get();

    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 120;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 64;

    bime::TranslatorCore core(cfg, cb, &cap, std::move(backend));
    ASSERT_TRUE(core.init(cfg));

    // Submit seq 1, 2, 3 rapidly inside debounce window -> Latest-Wins overwrites 1 and 2
    const char* c1[] = {"我想去吃火锅"};
    const char* c2[] = {"明天下午三点开会"};
    const char* c3[] = {"的", "a", "𠮷", "𪚥", "人工智能正在改变世界"};  // 1-char UTF-8 (BMP & SMP) OOVs + valid sentence

    ASSERT_EQ(core.translate_async(1, c1, 1), BIME_OK);
    ASSERT_EQ(core.translate_async(2, c2, 1), BIME_OK);
    ASSERT_EQ(core.translate_async(3, c3, 5), BIME_OK);

    {
        std::unique_lock<std::mutex> lock(cap.mtx);
        ASSERT_TRUE(cap.cv.wait_for(lock, std::chrono::seconds(2), [&cap]() {
            return !cap.seq_ids.empty();
        }));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    // Only seq 3 should fire; 1-char OOVs ("的", "a", "𠮷", "𪚥") must NOT hit NMT!
    EXPECT_EQ(backend_ptr->batch_calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(backend_ptr->log_mutex);
        ASSERT_EQ(backend_ptr->recorded_inputs.size(), 1u);
        ASSERT_EQ(backend_ptr->recorded_inputs[0].size(), 1u);
        EXPECT_EQ(backend_ptr->recorded_inputs[0][0], "人工智能正在改变世界");
    }

    {
        std::lock_guard<std::mutex> lock(cap.mtx);
        ASSERT_EQ(cap.seq_ids.size(), 1u);
        EXPECT_EQ(cap.seq_ids[0], 3u);
        ASSERT_EQ(cap.texts.size(), 5u);
        for (size_t i = 0; i < 4; ++i) {
            EXPECT_EQ(cap.texts[i], "");
            EXPECT_EQ(cap.sources[i], BIME_SRC_NONE);
        }
        EXPECT_EQ(cap.texts[4], "nmt_1_人工智能正在改变世界");
        EXPECT_EQ(cap.sources[4], BIME_SRC_NMT);
    }
}

TEST(TranslatorCoreSeqTest, StaleSeqDroppedAfterInFlightOrLanguageSwitch) {
    struct CallbackCapture {
        std::mutex mtx;
        std::condition_variable cv;
        std::vector<std::pair<uint64_t, bime_lang_t>> deliveries;
    } cap;

    auto cb = [](bime_batch_result_t* res, void* user_data) {
        auto* c = static_cast<CallbackCapture*>(user_data);
        {
            std::lock_guard<std::mutex> lock(c->mtx);
            c->deliveries.emplace_back(res->seq_id, res->lang);
        }
        bime_free_result(res);
        c->cv.notify_all();
    };

    auto backend = std::make_unique<MockSeqBackend>();
    backend->delay_ms = 80;

    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 10;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 64;

    bime::TranslatorCore core(cfg, cb, &cap, std::move(backend));
    ASSERT_TRUE(core.init(cfg));

    const char* s_old[] = {"我想去吃火锅"};
    ASSERT_EQ(core.translate_async(100, s_old, 1), BIME_OK);
    // Let worker enter translate_batch (80ms)
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // Switch language while seq 100 is in-flight -> seq 100 must be dropped!
    ASSERT_EQ(core.switch_language(BIME_LANG_JA), BIME_OK);

    const char* s_new[] = {"明天下午三点开会"};
    ASSERT_EQ(core.translate_async(101, s_new, 1), BIME_OK);

    {
        std::unique_lock<std::mutex> lock(cap.mtx);
        ASSERT_TRUE(cap.cv.wait_for(lock, std::chrono::seconds(2), [&cap]() {
            return !cap.deliveries.empty();
        }));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::lock_guard<std::mutex> lock(cap.mtx);
    ASSERT_EQ(cap.deliveries.size(), 1u);
    EXPECT_EQ(cap.deliveries[0].first, 101u);
    EXPECT_EQ(cap.deliveries[0].second, BIME_LANG_JA);
}

TEST(TranslatorCoreSeqTest, DuplicateOovBatchIsDeduplicatedBeforeBackend) {
    struct CallbackCapture {
        std::mutex mtx;
        std::condition_variable cv;
        std::vector<std::string> texts;
        std::vector<uint8_t> sources;
        bool done = false;
    } cap;

    auto cb = [](bime_batch_result_t* res, void* user_data) {
        auto* c = static_cast<CallbackCapture*>(user_data);
        {
            std::lock_guard<std::mutex> lock(c->mtx);
            for (size_t i = 0; i < res->count; ++i) {
                c->texts.emplace_back(res->items[i].text_utf8 ? res->items[i].text_utf8 : "");
                c->sources.push_back(res->items[i].source);
            }
            c->done = true;
        }
        bime_free_result(res);
        c->cv.notify_all();
    };

    auto backend = std::make_unique<MockSeqBackend>();
    auto* backend_ptr = backend.get();

    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 10;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 64;

    bime::TranslatorCore core(cfg, cb, &cap, std::move(backend));
    ASSERT_TRUE(core.init(cfg));

    const char* cands[] = {"我想去吃火锅", "人工智能正在改变世界", "我想去吃火锅"};
    ASSERT_EQ(core.translate_async(77, cands, 3), BIME_OK);

    {
        std::unique_lock<std::mutex> lock(cap.mtx);
        ASSERT_TRUE(cap.cv.wait_for(lock, std::chrono::seconds(2), [&cap]() {
            return cap.done;
        }));
    }

    // Backend must only receive 2 unique OOV inputs, not 3!
    EXPECT_EQ(backend_ptr->batch_calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(backend_ptr->log_mutex);
        ASSERT_EQ(backend_ptr->recorded_inputs.size(), 1u);
        ASSERT_EQ(backend_ptr->recorded_inputs[0].size(), 2u);
    }

    std::lock_guard<std::mutex> lock(cap.mtx);
    ASSERT_EQ(cap.texts.size(), 3u);
    EXPECT_EQ(cap.texts[0], "nmt_1_我想去吃火锅");
    EXPECT_EQ(cap.texts[1], "nmt_1_人工智能正在改变世界");
    EXPECT_EQ(cap.texts[2], "nmt_1_我想去吃火锅");
    EXPECT_EQ(cap.sources[0], BIME_SRC_NMT);
    EXPECT_EQ(cap.sources[2], BIME_SRC_NMT);
}

TEST(TranslatorCoreSeqTest, PureAsciiTokensSkipNmtWhileMixedCnEnTranslates) {
    struct CallbackCapture {
        std::mutex mtx;
        std::condition_variable cv;
        std::vector<std::string> texts;
        std::vector<uint8_t> sources;
        bool done = false;
    } cap;

    auto cb = [](bime_batch_result_t* res, void* user_data) {
        auto* c = static_cast<CallbackCapture*>(user_data);
        {
            std::lock_guard<std::mutex> lock(c->mtx);
            for (size_t i = 0; i < res->count; ++i) {
                c->texts.emplace_back(res->items[i].text_utf8 ? res->items[i].text_utf8 : "");
                c->sources.push_back(res->items[i].source);
            }
            c->done = true;
        }
        bime_free_result(res);
        c->cv.notify_all();
    };

    auto backend = std::make_unique<MockSeqBackend>();
    auto* backend_ptr = backend.get();

    bime_init_config_t cfg{};
    cfg.assets_root_utf8 = "";
    cfg.initial_lang = BIME_LANG_EN;
    cfg.debounce_ms = 10;
    cfg.idle_unload_minutes = 10;
    cfg.lru_capacity = 64;

    bime::TranslatorCore core(cfg, cb, &cap, std::move(backend));
    ASSERT_TRUE(core.init(cfg));

    // Sync pure-ASCII tokens (e.g. ChatGPT / Python / VSCode) must skip Chinese-source NMT immediately
    bime_batch_result_t* sync_res = nullptr;
    ASSERT_EQ(core.translate_sync("ChatGPT", 400, &sync_res), BIME_OK);
    ASSERT_NE(sync_res, nullptr);
    EXPECT_EQ(sync_res->items[0].text_utf8, nullptr);
    EXPECT_EQ(sync_res->items[0].source, BIME_SRC_NONE);
    bime::TranslatorCore::free_result(sync_res);
    EXPECT_EQ(backend_ptr->batch_calls.load(), 0);

    // Async batch containing pure-ASCII tokens + mixed CN/EN sentence: ONLY mixed sentence hits NMT
    const char* cands[] = {"Python", "VSCode", "ChatGPT", "我用Python写代码"};
    ASSERT_EQ(core.translate_async(88, cands, 4), BIME_OK);

    {
        std::unique_lock<std::mutex> lock(cap.mtx);
        ASSERT_TRUE(cap.cv.wait_for(lock, std::chrono::seconds(2), [&cap]() {
            return cap.done;
        }));
    }

    EXPECT_EQ(backend_ptr->batch_calls.load(), 1);
    {
        std::lock_guard<std::mutex> lock(backend_ptr->log_mutex);
        ASSERT_EQ(backend_ptr->recorded_inputs.size(), 1u);
        ASSERT_EQ(backend_ptr->recorded_inputs[0].size(), 1u);
        EXPECT_EQ(backend_ptr->recorded_inputs[0][0], "我用Python写代码");
    }

    std::lock_guard<std::mutex> lock(cap.mtx);
    ASSERT_EQ(cap.texts.size(), 4u);
    EXPECT_EQ(cap.texts[0], "");
    EXPECT_EQ(cap.texts[1], "");
    EXPECT_EQ(cap.texts[2], "");
    EXPECT_EQ(cap.texts[3], "nmt_1_我用Python写代码");
    EXPECT_EQ(cap.sources[0], BIME_SRC_NONE);
    EXPECT_EQ(cap.sources[3], BIME_SRC_NMT);
}
