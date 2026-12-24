#include "translator_core.hpp"

#include "ct2_backend.hpp"

#include <spdlog/spdlog.h>

#include <cstring>
#include <unordered_map>

namespace bime {

namespace {

std::string trim_ws(const std::string& s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

}  // namespace

size_t TranslatorCore::utf8_codepoint_count(const std::string& utf8) {
    size_t count = 0;
    for (unsigned char c : utf8) {
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

bool TranslatorCore::is_single_char_or_empty(const std::string& utf8) {
    const std::string trimmed = trim_ws(utf8);
    if (trimmed.empty()) {
        return true;
    }
    return utf8_codepoint_count(trimmed) <= 1;
}

bool TranslatorCore::is_ascii_only(const std::string& utf8) {
    for (unsigned char c : utf8) {
        if (c >= 0x80u) {
            return false;
        }
    }
    return true;
}

bime_batch_result_t* TranslatorCore::allocate_result(
    uint64_t seq_id,
    bime_lang_t lang,
    const std::vector<std::string>& texts,
    const std::vector<bime_source_t>& sources) {
    auto* res = new bime_batch_result_t{};
    res->seq_id = seq_id;
    res->lang = lang;
    res->count = texts.size();
    if (res->count > 0) {
        res->items = new bime_item_t[res->count]{};
        for (size_t i = 0; i < res->count; ++i) {
            res->items[i].source = static_cast<uint8_t>(sources[i]);
            if (!texts[i].empty()) {
                char* buf = new char[texts[i].size() + 1];
                std::memcpy(buf, texts[i].data(), texts[i].size());
                buf[texts[i].size()] = '\0';
                res->items[i].text_utf8 = buf;
            } else {
                res->items[i].text_utf8 = nullptr;
            }
        }
    }
    return res;
}

void TranslatorCore::free_result(bime_batch_result_t* result) {
    if (!result) {
        return;
    }
    if (result->items) {
        for (size_t i = 0; i < result->count; ++i) {
            delete[] result->items[i].text_utf8;
        }
        delete[] result->items;
    }
    delete result;
}

TranslatorCore::TranslatorCore(const bime_init_config_t& cfg,
                               bime_async_cb_t async_cb,
                               void* user_data,
                               std::unique_ptr<INmtBackend> backend,
                               ClockFn clock_fn)
    : lang_mgr_(cfg.assets_root_utf8 ? cfg.assets_root_utf8 : "")
    , lru_(cfg.lru_capacity == 0 ? 4096 : cfg.lru_capacity)
    , backend_(backend ? std::move(backend) : std::make_unique<Ct2Backend>())
    , async_cb_(async_cb)
    , user_data_(user_data)
    , debounce_ms_(cfg.debounce_ms)
    , idle_unload_minutes_(cfg.idle_unload_minutes)
    , now_fn_(clock_fn ? std::move(clock_fn) : []() { return Clock::now(); })
    , last_nmt_activity_(now_fn_()) {}

TranslatorCore::~TranslatorCore() {
    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        stopping_ = true;
        pending_async_.reset();
        if (pending_sync_) {
            std::lock_guard<std::mutex> slock(pending_sync_->mtx);
            pending_sync_->cancelled = true;
            pending_sync_->done = true;
            pending_sync_->cv.notify_all();
            pending_sync_.reset();
        }
    }
    slot_cv_.notify_all();
    idle_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    if (backend_) {
        backend_->unload_all();
    }
}

bool TranslatorCore::init(const bime_init_config_t& cfg, std::string* err_msg) {
    if (!LanguageManager::is_valid_lang(cfg.initial_lang)) {
        if (err_msg) *err_msg = "Invalid initial_lang";
        return false;
    }

    const std::string assets_root = cfg.assets_root_utf8 ? cfg.assets_root_utf8 : "";
    const std::string manifest = cfg.model_manifest_utf8 ? cfg.model_manifest_utf8 : "";

    std::string backend_err;
    backend_initialized_ = backend_->init(assets_root, manifest, &backend_err);
    if (!backend_initialized_) {
        // Log warning: Tier 1 DictStore can still serve lookups even if manifest is absent.
        spdlog::warn("NMT backend init failed (Tier 2 disabled): {}", backend_err);
    } else {
        backend_->set_pivot_cache_capacity(lru_.capacity());
    }

    if (lang_mgr_.switch_language(cfg.initial_lang) != BIME_OK) {
        if (err_msg) *err_msg = "Failed to switch to initial_lang";
        return false;
    }

    worker_thread_ = std::thread(&TranslatorCore::worker_loop, this);
    return true;
}

bime_status_t TranslatorCore::switch_language(bime_lang_t lang) {
    const bime_status_t st = lang_mgr_.switch_language(lang);
    if (st != BIME_OK) {
        return st;
    }

    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        latest_submission_id_.fetch_add(1, std::memory_order_acq_rel);
        pending_async_.reset();
        lang_cleanup_requested_ = true;
    }
    slot_cv_.notify_one();
    return BIME_OK;
}

bime_lang_t TranslatorCore::get_language() const {
    return lang_mgr_.active_lang();
}

bime_status_t TranslatorCore::lookup_dict_batch(uint64_t seq_id,
                                                const char* const* candidates_utf8,
                                                size_t count,
                                                bime_batch_result_t** out_result) {
    if (!out_result || (count > 0 && !candidates_utf8)) {
        return BIME_ERR_INVALID_ARG;
    }
    *out_result = nullptr;

    const bime_lang_t lang = lang_mgr_.active_lang();
    std::vector<std::string> texts(count);
    std::vector<bime_source_t> sources(count, BIME_SRC_NONE);

    if (lang != BIME_LANG_OFF && count > 0) {
        const auto dict_hits = lang_mgr_.lookup_dict_batch(candidates_utf8, count);
        for (size_t i = 0; i < count; ++i) {
            if (dict_hits[i].has_value() && !dict_hits[i]->empty()) {
                texts[i] = *dict_hits[i];
                sources[i] = BIME_SRC_DICT;
            } else if (candidates_utf8[i] && candidates_utf8[i][0] != '\0') {
                if (lru_.get_into(lang, candidates_utf8[i], texts[i]) && !texts[i].empty()) {
                    sources[i] = BIME_SRC_LRU;
                }
            }
        }
    }

    *out_result = allocate_result(seq_id, lang, texts, sources);
    return BIME_OK;
}

bime_status_t TranslatorCore::translate_async(uint64_t seq_id,
                                              const char* const* candidates_utf8,
                                              size_t count) {
    if (count > 0 && !candidates_utf8) {
        return BIME_ERR_INVALID_ARG;
    }

    const uint64_t epoch = lang_mgr_.epoch_seq();
    const bime_lang_t lang = lang_mgr_.active_lang();

    if (lang == BIME_LANG_OFF || !backend_initialized_ || count == 0) {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        latest_submission_id_.fetch_add(1, std::memory_order_acq_rel);
        pending_async_.reset();
        return BIME_OK;
    }

    PendingAsyncTask task;
    task.seq_id = seq_id;
    task.epoch = epoch;
    task.lang = lang;
    task.ready_time = now_fn_() + std::chrono::milliseconds(debounce_ms_);
    task.candidates.resize(count);
    task.prefilled_texts.resize(count);
    task.prefilled_sources.assign(count, BIME_SRC_NONE);

    const auto dict_hits = lang_mgr_.lookup_dict_batch(candidates_utf8, count);
    std::unordered_map<std::string, size_t> unique_oov_pos;

    for (size_t i = 0; i < count; ++i) {
        const char* raw = candidates_utf8[i] ? candidates_utf8[i] : "";
        task.candidates[i] = raw;
        if (dict_hits[i].has_value() && !dict_hits[i]->empty()) {
            task.prefilled_texts[i] = *dict_hits[i];
            task.prefilled_sources[i] = BIME_SRC_DICT;
            continue;
        }
        if (!task.candidates[i].empty()) {
            if (lru_.get_into(lang, task.candidates[i], task.prefilled_texts[i]) &&
                !task.prefilled_texts[i].empty()) {
                task.prefilled_sources[i] = BIME_SRC_LRU;
                continue;
            }
        }
        // Skip 1-char UTF-8 candidates and pure-ASCII tokens (e.g. Python/VSCode/ChatGPT)
        // so Chinese-source NMT never wastes latency or hallucinates on Latin tokens.
        if (!is_single_char_or_empty(task.candidates[i]) &&
            !is_ascii_only(task.candidates[i])) {
            task.oov_indices.push_back(i);
            if (unique_oov_pos.find(task.candidates[i]) == unique_oov_pos.end()) {
                unique_oov_pos.emplace(task.candidates[i], task.oov_texts.size());
                task.oov_texts.push_back(task.candidates[i]);
            }
        }
    }

    if (!task.oov_texts.empty() && !backend_->is_language_available(lang)) {
        // Optional language pack not installed on disk: skip NMT and deliver Tier 1 hits immediately.
        task.skip_nmt = true;
        task.ready_time = now_fn_();
    }

    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        const uint64_t sub_id = latest_submission_id_.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (task.oov_texts.empty()) {
            pending_async_.reset();
            return BIME_OK;
        }
        task.submission_id = sub_id;
        pending_async_ = std::move(task);
    }
    slot_cv_.notify_one();
    return BIME_OK;
}

bime_status_t TranslatorCore::translate_sync(const char* candidate_utf8,
                                             uint32_t timeout_ms,
                                             bime_batch_result_t** out_result) {
    if (!candidate_utf8 || !out_result) {
        return BIME_ERR_INVALID_ARG;
    }
    *out_result = nullptr;

    const bime_lang_t lang = lang_mgr_.active_lang();
    if (lang == BIME_LANG_OFF) {
        return BIME_ERR_MODEL_UNLOADED;
    }

    const std::string input(candidate_utf8);
    if (input.empty()) {
        return BIME_ERR_INVALID_ARG;
    }

    // Tier 1 lookup first (< 1 ms)
    if (auto dict_hit = lang_mgr_.lookup_dict(candidate_utf8)) {
        if (!dict_hit->empty()) {
            *out_result = allocate_result(0, lang, {*dict_hit}, {BIME_SRC_DICT});
            return BIME_OK;
        }
    }

    // LRU lookup second (< 1 ms, zero extra key allocation)
    {
        std::string cached_val;
        if (lru_.get_into(lang, input, cached_val) && !cached_val.empty()) {
            *out_result = allocate_result(0, lang, {cached_val}, {BIME_SRC_LRU});
            return BIME_OK;
        }
    }

    // Single-char & pure-ASCII OOV filter (caller falls back to original Latin token)
    if (is_single_char_or_empty(input) || is_ascii_only(input)) {
        *out_result = allocate_result(0, lang, {""}, {BIME_SRC_NONE});
        return BIME_OK;
    }

    if (!backend_initialized_) {
        return BIME_ERR_MODEL_UNLOADED;
    }

    // Graceful missing-model degradation: return empty NMT fallback immediately (< 0.1 ms).
    if (!backend_->is_language_available(lang)) {
        *out_result = allocate_result(0, lang, {""}, {BIME_SRC_NONE});
        return BIME_OK;
    }

    auto req = std::make_shared<SyncRequest>();
    req->lang = lang;
    req->epoch = lang_mgr_.epoch_seq();
    req->text = input;

    {
        std::lock_guard<std::mutex> lock(slot_mutex_);
        if (stopping_) {
            return BIME_ERR_INTERNAL;
        }
        if (pending_sync_) {
            std::lock_guard<std::mutex> old_lock(pending_sync_->mtx);
            pending_sync_->cancelled = true;
            pending_sync_->done = true;
            pending_sync_->cv.notify_all();
        }
        pending_sync_ = req;
    }
    slot_cv_.notify_one();

    const uint32_t effective_timeout = (timeout_ms == 0) ? 400 : timeout_ms;
    std::unique_lock<std::mutex> rlock(req->mtx);
    const bool finished = req->cv.wait_for(
        rlock,
        std::chrono::milliseconds(effective_timeout),
        [&req]() { return req->done; });

    if (!finished) {
        req->cancelled = true;
        return BIME_ERR_TIMEOUT;
    }

    if (!req->ok) {
        return BIME_ERR_INTERNAL;
    }

    const bime_source_t src = req->result_text.empty() ? BIME_SRC_NONE : BIME_SRC_NMT;
    *out_result = allocate_result(0, req->lang, {req->result_text}, {src});
    return BIME_OK;
}

void TranslatorCore::notify_idle_tick() {
    std::unique_lock<std::mutex> lock(slot_mutex_);
    if (stopping_ || !backend_ || !backend_->is_loaded()) {
        return;
    }
    const auto elapsed = now_fn_() - last_nmt_activity_;
    if (idle_unload_minutes_ == 0 ||
        elapsed >= std::chrono::minutes(idle_unload_minutes_)) {
        unload_all_requested_ = true;
        slot_cv_.notify_one();
        idle_cv_.wait(lock, [this]() { return stopping_ || !unload_all_requested_; });
    }
}

bool TranslatorCore::is_nmt_loaded() const {
    return backend_ && backend_->is_loaded();
}

void TranslatorCore::execute_sync_request(const std::shared_ptr<SyncRequest>& req) {
    {
        std::lock_guard<std::mutex> rlock(req->mtx);
        if (req->cancelled) {
            return;
        }
    }

    std::vector<std::string> outputs;
    std::string err;
    const bool ok = backend_->translate_batch(req->lang, {req->text}, outputs, &err);
    {
        std::lock_guard<std::mutex> slock(slot_mutex_);
        last_nmt_activity_ = now_fn_();
    }

    std::string out_text;
    if (ok && !outputs.empty()) {
        out_text = outputs[0];
        if (!out_text.empty()) {
            lru_.put(req->lang, req->text, out_text);
        }
    } else if (!ok) {
        spdlog::warn("Sync NMT translation failed: {}", err);
    }

    std::lock_guard<std::mutex> rlock(req->mtx);
    req->ok = ok;
    req->result_text = std::move(out_text);
    req->err_msg = std::move(err);
    req->done = true;
    req->cv.notify_all();
}

void TranslatorCore::execute_async_task(PendingAsyncTask task) {
    if (task.epoch != lang_mgr_.epoch_seq() ||
        task.submission_id != latest_submission_id_.load(std::memory_order_acquire)) {
        return;
    }

    if (!task.skip_nmt) {
        std::vector<std::string> oov_outputs;
        std::string err;
        const bool ok = backend_->translate_batch(task.lang, task.oov_texts, oov_outputs, &err);
        {
            std::lock_guard<std::mutex> slock(slot_mutex_);
            last_nmt_activity_ = now_fn_();
        }

        if (!ok) {
            spdlog::warn("Async NMT translation failed: {}", err);
            return;
        }

        std::unordered_map<std::string, std::string> translated_map;
        for (size_t i = 0; i < task.oov_texts.size() && i < oov_outputs.size(); ++i) {
            if (!oov_outputs[i].empty()) {
                lru_.put(task.lang, task.oov_texts[i], oov_outputs[i]);
                translated_map.emplace(task.oov_texts[i], oov_outputs[i]);
            }
        }

        // Re-check staleness after NMT execution before invoking async_cb.
        if (stopping_ ||
            task.epoch != lang_mgr_.epoch_seq() ||
            task.submission_id != latest_submission_id_.load(std::memory_order_acquire)) {
            return;
        }

        for (size_t idx : task.oov_indices) {
            auto it = translated_map.find(task.candidates[idx]);
            if (it != translated_map.end() && !it->second.empty()) {
                task.prefilled_texts[idx] = it->second;
                task.prefilled_sources[idx] = BIME_SRC_NMT;
            }
        }
    } else if (stopping_ ||
               task.epoch != lang_mgr_.epoch_seq() ||
               task.submission_id != latest_submission_id_.load(std::memory_order_acquire)) {
        return;
    }

    if (async_cb_) {
        bime_batch_result_t* res = allocate_result(
            task.seq_id,
            task.lang,
            task.prefilled_texts,
            task.prefilled_sources);
        async_cb_(res, user_data_);
    }
}

void TranslatorCore::worker_loop() {
    while (true) {
        bool do_unload_all = false;
        bool do_lang_cleanup = false;
        bime_lang_t cleanup_lang = BIME_LANG_OFF;
        std::shared_ptr<SyncRequest> sync_req;
        std::optional<PendingAsyncTask> async_task;

        {
            std::unique_lock<std::mutex> lock(slot_mutex_);
            while (!stopping_) {
                if (unload_all_requested_) {
                    do_unload_all = true;
                    break;
                }
                if (lang_cleanup_requested_) {
                    do_lang_cleanup = true;
                    lang_cleanup_requested_ = false;
                    cleanup_lang = lang_mgr_.active_lang();
                    break;
                }
                if (pending_sync_) {
                    sync_req = std::move(pending_sync_);
                    pending_sync_.reset();
                    break;
                }
                if (pending_async_.has_value()) {
                    const auto now = now_fn_();
                    if (now >= pending_async_->ready_time) {
                        async_task = std::move(pending_async_);
                        pending_async_.reset();
                        break;
                    }
                    const auto wait_dur = pending_async_->ready_time - now;
                    slot_cv_.wait_for(lock, wait_dur);
                    continue;
                }
                slot_cv_.wait(lock);
            }
            if (stopping_) {
                if (unload_all_requested_) {
                    unload_all_requested_ = false;
                    idle_cv_.notify_all();
                }
                break;
            }
        }

        if (do_unload_all) {
            if (backend_) {
                backend_->unload_all();
            }
            std::lock_guard<std::mutex> lock(slot_mutex_);
            unload_all_requested_ = false;
            idle_cv_.notify_all();
            continue;
        }

        if (do_lang_cleanup) {
            if (backend_) {
                backend_->on_language_changed(cleanup_lang);
            }
            continue;
        }

        if (sync_req) {
            execute_sync_request(sync_req);
            continue;
        }

        if (async_task.has_value()) {
            execute_async_task(std::move(*async_task));
        }
    }
}

}  // namespace bime
