#include "ct2_backend.hpp"
#include "nmt_backend.hpp"
#include "translator_c_api.h"
#include "translator_core.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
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
}
