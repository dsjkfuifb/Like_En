#ifndef BIME_TRANSLATOR_C_API_H
#define BIME_TRANSLATOR_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #if defined(BIME_CORE_EXPORTS)
    #define BIME_API __declspec(dllexport)
  #else
    #define BIME_API __declspec(dllimport)
  #endif
#else
  #define BIME_API __attribute__((visibility("default")))
#endif

typedef struct bime_handle bime_handle_t;

typedef enum bime_lang {
    BIME_LANG_OFF = 0,
    BIME_LANG_EN  = 1,
    BIME_LANG_JA  = 2,
    BIME_LANG_KO  = 3,
    BIME_LANG_FR  = 4
} bime_lang_t;

typedef enum bime_status {
    BIME_OK                 = 0,
    BIME_ERR_INVALID_ARG    = 1,
    BIME_ERR_NOT_FOUND      = 2,
    BIME_ERR_TIMEOUT        = 3,
    BIME_ERR_MODEL_UNLOADED = 4,
    BIME_ERR_INTERNAL       = 5
} bime_status_t;

typedef enum bime_source {
    BIME_SRC_NONE = 0,
    BIME_SRC_DICT = 1,
    BIME_SRC_LRU  = 2,
    BIME_SRC_NMT  = 3
} bime_source_t;

typedef struct bime_item {
    const char* text_utf8;  /* NULL or "" means miss */
    uint8_t     source;     /* bime_source_t */
} bime_item_t;

typedef struct bime_batch_result {
    uint64_t     seq_id;
    bime_lang_t  lang;
    size_t       count;
    bime_item_t* items;     /* length == count, 1:1 with input candidates */
} bime_batch_result_t;

typedef struct bime_init_config {
    const char* assets_root_utf8;      /* root directory containing dicts/ and models/ */
    const char* model_manifest_utf8;   /* e.g. "models/manifest.json" */
    bime_lang_t initial_lang;
    uint32_t    debounce_ms;           /* default 150 */
    uint32_t    idle_unload_minutes;   /* default 10; 0 unloads on next bime_notify_idle_tick */
    uint32_t    lru_capacity;          /* default 4096 */
} bime_init_config_t;

/* Async callback: ownership transfers to receiver; must call bime_free_result */
typedef void (*bime_async_cb_t)(bime_batch_result_t* result, void* user_data);

/* Lifecycle management */
BIME_API bime_status_t bime_create(
    const bime_init_config_t* cfg,
    bime_async_cb_t           async_cb,
    void*                     user_data,
    bime_handle_t**           out_handle);

BIME_API void bime_destroy(bime_handle_t* handle);

/* Hot-switch language (atomically bumps internal seq_id and invalidates stale async tasks) */
BIME_API bime_status_t bime_switch_language(bime_handle_t* handle, bime_lang_t lang);
BIME_API bime_lang_t   bime_get_language(const bime_handle_t* handle);

/* Tier 1 + LRU synchronous batch lookup (<1ms, safe on main thread) */
BIME_API bime_status_t bime_lookup_dict_batch(
    bime_handle_t*        handle,
    uint64_t              seq_id,
    const char* const*    candidates_utf8,
    size_t                count,
    bime_batch_result_t** out_result);

/* Tier 2 async debounced batch translation (skips hits and single-char CJK/UTF-8 OOVs, single-slot Latest-Wins) */
BIME_API bime_status_t bime_translate_async(
    bime_handle_t*     handle,
    uint64_t           seq_id,
    const char* const* candidates_utf8,
    size_t             count);

/* Shift+Space synchronous fast-path (skips debounce, bounded timeout e.g. 400ms) */
BIME_API bime_status_t bime_translate_sync(
    bime_handle_t*        handle,
    const char*           candidate_utf8,
    uint32_t              timeout_ms,
    bime_batch_result_t** out_result);

/* Lifecycle heartbeat: checks idle timeout and unloads NMT models */
BIME_API void bime_notify_idle_tick(bime_handle_t* handle);

/* Free all result structures allocated by this DLL (callers must never free/delete directly) */
BIME_API void bime_free_result(bime_batch_result_t* result);

#ifdef __cplusplus
}
#endif

#endif /* BIME_TRANSLATOR_C_API_H */
