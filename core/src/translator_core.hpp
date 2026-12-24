#pragma once

#include "language_manager.hpp"
#include "lru_cache.hpp"
#include "nmt_backend.hpp"
#include "translator_c_api.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace bime {

class TranslatorCore {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using ClockFn = std::function<TimePoint()>;

    TranslatorCore(const bime_init_config_t& cfg,
                   bime_async_cb_t async_cb,
                   void* user_data,
                   std::unique_ptr<INmtBackend> backend = nullptr,
                   ClockFn clock_fn = nullptr);
    ~TranslatorCore();

    TranslatorCore(const TranslatorCore&) = delete;
    TranslatorCore& operator=(const TranslatorCore&) = delete;

    bool init(const bime_init_config_t& cfg, std::string* err_msg = nullptr);

    bime_status_t switch_language(bime_lang_t lang);
    bime_lang_t get_language() const;

    bime_status_t lookup_dict_batch(uint64_t seq_id,
                                    const char* const* candidates_utf8,
                                    size_t count,
                                    bime_batch_result_t** out_result);

    bime_status_t translate_async(uint64_t seq_id,
                                  const char* const* candidates_utf8,
                                  size_t count);

    bime_status_t translate_sync(const char* candidate_utf8,
                                 uint32_t timeout_ms,
                                 bime_batch_result_t** out_result);

    void notify_idle_tick();

    bool is_nmt_loaded() const;

    static size_t utf8_codepoint_count(const std::string& utf8);
    static bool is_single_char_or_empty(const std::string& utf8);
    static bool is_ascii_only(const std::string& utf8);
    static bime_batch_result_t* allocate_result(uint64_t seq_id,
                                                bime_lang_t lang,
                                                const std::vector<std::string>& texts,
                                                const std::vector<bime_source_t>& sources);
    static void free_result(bime_batch_result_t* result);

private:
    struct PendingAsyncTask {
        uint64_t seq_id = 0;
        uint64_t epoch = 0;
        uint64_t submission_id = 0;
        bime_lang_t lang = BIME_LANG_OFF;
        TimePoint ready_time;
        std::vector<std::string> candidates;
        std::vector<std::string> prefilled_texts;
        std::vector<bime_source_t> prefilled_sources;
        std::vector<size_t> oov_indices;
        std::vector<std::string> oov_texts;
        bool skip_nmt = false;
    };

    struct SyncRequest {
        bime_lang_t lang = BIME_LANG_OFF;
        uint64_t epoch = 0;
        std::string text;
        std::mutex mtx;
        std::condition_variable cv;
        bool done = false;
        bool cancelled = false;
        bool ok = false;
        std::string result_text;
        std::string err_msg;
    };

    void worker_loop();
    void execute_async_task(PendingAsyncTask task);
    void execute_sync_request(const std::shared_ptr<SyncRequest>& req);

    LanguageManager lang_mgr_;
    LruCache lru_;
    std::unique_ptr<INmtBackend> backend_;
    bime_async_cb_t async_cb_ = nullptr;
    void* user_data_ = nullptr;
    uint32_t debounce_ms_ = 75;
    uint32_t idle_unload_minutes_ = 10;
    ClockFn now_fn_;

    bool backend_initialized_ = false;
    std::atomic<uint64_t> latest_submission_id_{0};

    mutable std::mutex slot_mutex_;
    std::condition_variable slot_cv_;
    std::condition_variable idle_cv_;
    bool stopping_ = false;
    bool unload_all_requested_ = false;
    bool lang_cleanup_requested_ = false;
    std::optional<PendingAsyncTask> pending_async_;
    std::shared_ptr<SyncRequest> pending_sync_;
    TimePoint last_nmt_activity_;

    std::thread worker_thread_;
};

}  // namespace bime
