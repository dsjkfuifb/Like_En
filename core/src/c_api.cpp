#include "translator_c_api.h"
#include "translator_core.hpp"

#include <memory>
#include <new>

struct bime_handle {
    std::unique_ptr<bime::TranslatorCore> core;
};

extern "C" {

BIME_API bime_status_t bime_create(
    const bime_init_config_t* cfg,
    bime_async_cb_t           async_cb,
    void*                     user_data,
    bime_handle_t**           out_handle) {
    if (!cfg || !out_handle || !cfg->assets_root_utf8) {
        return BIME_ERR_INVALID_ARG;
    }
    *out_handle = nullptr;

    if (!bime::LanguageManager::is_valid_lang(cfg->initial_lang)) {
        return BIME_ERR_INVALID_ARG;
    }

    try {
        auto core = std::make_unique<bime::TranslatorCore>(*cfg, async_cb, user_data);
        std::string err;
        if (!core->init(*cfg, &err)) {
            return BIME_ERR_INTERNAL;
        }
        auto* handle = new bime_handle{std::move(core)};
        *out_handle = handle;
        return BIME_OK;
    } catch (const std::bad_alloc&) {
        return BIME_ERR_INTERNAL;
    } catch (...) {
        return BIME_ERR_INTERNAL;
    }
}

BIME_API void bime_destroy(bime_handle_t* handle) {
    try {
        delete handle;
    } catch (...) {
    }
}

BIME_API bime_status_t bime_switch_language(bime_handle_t* handle, bime_lang_t lang) {
    if (!handle || !handle->core) {
        return BIME_ERR_INVALID_ARG;
    }
    try {
        return handle->core->switch_language(lang);
    } catch (...) {
        return BIME_ERR_INTERNAL;
    }
}

BIME_API bime_lang_t bime_get_language(const bime_handle_t* handle) {
    if (!handle || !handle->core) {
        return BIME_LANG_OFF;
    }
    try {
        return handle->core->get_language();
    } catch (...) {
        return BIME_LANG_OFF;
    }
}

BIME_API bime_status_t bime_lookup_dict_batch(
    bime_handle_t*        handle,
    uint64_t              seq_id,
    const char* const*    candidates_utf8,
    size_t                count,
    bime_batch_result_t** out_result) {
    if (!handle || !handle->core) {
        return BIME_ERR_INVALID_ARG;
    }
    try {
        return handle->core->lookup_dict_batch(seq_id, candidates_utf8, count, out_result);
    } catch (...) {
        return BIME_ERR_INTERNAL;
    }
}

BIME_API bime_status_t bime_translate_async(
    bime_handle_t*     handle,
    uint64_t           seq_id,
    const char* const* candidates_utf8,
    size_t             count) {
    if (!handle || !handle->core) {
        return BIME_ERR_INVALID_ARG;
    }
    try {
        return handle->core->translate_async(seq_id, candidates_utf8, count);
    } catch (...) {
        return BIME_ERR_INTERNAL;
    }
}

BIME_API bime_status_t bime_translate_sync(
    bime_handle_t*        handle,
    const char*           candidate_utf8,
    uint32_t              timeout_ms,
    bime_batch_result_t** out_result) {
    if (!handle || !handle->core) {
        return BIME_ERR_INVALID_ARG;
    }
    try {
        return handle->core->translate_sync(candidate_utf8, timeout_ms, out_result);
    } catch (...) {
        return BIME_ERR_INTERNAL;
    }
}

BIME_API void bime_notify_idle_tick(bime_handle_t* handle) {
    if (!handle || !handle->core) {
        return;
    }
    try {
        handle->core->notify_idle_tick();
    } catch (...) {
    }
}

BIME_API void bime_free_result(bime_batch_result_t* result) {
    try {
        bime::TranslatorCore::free_result(result);
    } catch (...) {
    }
}

}  // extern "C"
