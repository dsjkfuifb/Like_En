#pragma once

#include "translator_c_api.h"

#include <string>
#include <vector>

namespace bime {

class INmtBackend {
public:
    virtual ~INmtBackend() = default;

    virtual bool init(const std::string& assets_root_utf8,
                      const std::string& manifest_path_utf8,
                      std::string* err_msg = nullptr) = 0;

    virtual bool ensure_loaded(bime_lang_t lang, std::string* err_msg = nullptr) = 0;

    // Unloads any models not needed for new_lang (or all models if new_lang == BIME_LANG_OFF).
    virtual void on_language_changed(bime_lang_t new_lang) = 0;

    // Unloads all NMT translators and tokenizers to drop RSS back below idle SLA.
    virtual void unload_all() = 0;

    virtual bool is_loaded() const = 0;

    // Returns true if the model assets for `lang` are installed/available on disk.
    virtual bool is_language_available(bime_lang_t /*lang*/) const { return true; }

    // Configures internal intermediate pivot cache capacity (0 or N).
    virtual void set_pivot_cache_capacity(size_t /*capacity*/) {}

    virtual bool translate_batch(bime_lang_t lang,
                                 const std::vector<std::string>& inputs_utf8,
                                 std::vector<std::string>& outputs_utf8,
                                 std::string* err_msg = nullptr) = 0;
};

}  // namespace bime
