#pragma once

#include "nmt_backend.hpp"

#include <chrono>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ctranslate2 {
class Translator;
}

namespace sentencepiece {
class SentencePieceProcessor;
}

namespace bime {

class Ct2Backend final : public INmtBackend {
public:
    Ct2Backend();
    ~Ct2Backend() override;

    bool init(const std::string& assets_root_utf8,
              const std::string& manifest_path_utf8,
              std::string* err_msg = nullptr) override;

    bool ensure_loaded(bime_lang_t lang, std::string* err_msg = nullptr) override;
    void on_language_changed(bime_lang_t new_lang) override;
    void unload_all() override;
    bool is_loaded() const override;
    bool is_language_available(bime_lang_t lang) const override;
    void set_pivot_cache_capacity(size_t capacity) override;

    bool translate_batch(bime_lang_t lang,
                         const std::vector<std::string>& inputs_utf8,
                         std::vector<std::string>& outputs_utf8,
                         std::string* err_msg = nullptr) override;

    // Exposed for deterministic unit testing of decoding bounds & output post-processing.
    static size_t compute_dynamic_max_length(
        const std::vector<std::string>& inputs_utf8,
        const std::vector<std::vector<std::string>>& batch_tokens,
        size_t max_cap);

    static std::string post_process_output(
        bime_lang_t lang,
        const std::string& source_utf8,
        const std::string& raw_output_utf8,
        bool strip_short_period = true);

private:
    struct ModelSpec {
        std::string key;
        std::string model_id;
        std::string arch;
        std::string model_dir_abs;
        std::string source_spm_abs;
        std::string target_spm_abs;
        std::string sha256;
        int beam_size_override = 0;  // 0 => inherit global beam_size_
    };

    struct LoadedModel {
        LoadedModel();
        ~LoadedModel();
        LoadedModel(LoadedModel&&) noexcept;
        LoadedModel& operator=(LoadedModel&&) noexcept;
        LoadedModel(const LoadedModel&) = delete;
        LoadedModel& operator=(const LoadedModel&) = delete;

        std::unique_ptr<sentencepiece::SentencePieceProcessor> sp_src;
        std::unique_ptr<sentencepiece::SentencePieceProcessor> sp_tgt;
        std::unique_ptr<ctranslate2::Translator> translator;
    };

    // Bounded LRU cache for intermediate zh->en pivot outputs (reused across EN/KO/FR).
    struct PivotEntry {
        std::string key;
        std::string value;
        int beam_size = 1;
    };

    struct PivotLru {
        using ListType = std::list<PivotEntry>;
        size_t capacity = 4096;
        // Declared before index so index is destroyed before items.
        ListType items;
        std::unordered_map<std::string_view, ListType::iterator> index;

        bool get(std::string_view key, int min_beam, std::string& out);
        void put(std::string_view key, std::string_view value, int beam_size);
        void clear();
        void set_capacity(size_t cap);
    };

    struct AvailabilityCacheEntry {
        bool available = false;
        std::chrono::steady_clock::time_point checked_at{};
    };

    bool is_model_present_on_disk_locked(const ModelSpec& spec) const;
    bool is_language_available_locked(bime_lang_t lang) const;
    void log_missing_models_once_locked(bime_lang_t lang) const;

    bool ensure_loaded_locked(bime_lang_t lang, std::string* err_msg);
    void unload_all_locked();
    bool load_v2_model_locked(const ModelSpec& spec, std::string* err_msg);
    bool run_marian_hop_locked(const std::string& model_key,
                               const std::vector<std::string>& inputs,
                               std::vector<std::string>& outputs,
                               bool use_pivot_cache,
                               int route_beam_override,
                               std::string* err_msg);

    static std::string lang_to_key(bime_lang_t lang);
    static std::string trim_ascii(const std::string& s);

    mutable std::mutex mutex_;
    bool initialized_ = false;
    int schema_version_ = 2;
    int beam_size_ = 1;
    int intra_threads_ = 4;
    int max_decoding_length_ = 64;
    float repetition_penalty_ = 1.15f;
    size_t no_repeat_ngram_size_ = 3;
    bool disable_unk_ = true;

    // Schema v2 (per-language / 2-hop pivot MarianMT)
    std::unordered_map<std::string, ModelSpec> model_specs_;
    std::map<bime_lang_t, std::vector<std::string>> routes_;
    std::map<bime_lang_t, std::vector<int>> route_beam_sizes_;
    std::unordered_map<std::string, LoadedModel> loaded_models_;
    PivotLru pivot_cache_;
    mutable std::map<bime_lang_t, AvailabilityCacheEntry> availability_cache_;
    mutable std::unordered_set<std::string> missing_model_logged_;

    // Schema v1 (single multilingual model backward compatibility)
    std::string v1_model_dir_abs_;
    std::string v1_spm_abs_;
    std::string v1_src_lang_code_;
    std::map<bime_lang_t, std::string> v1_tgt_lang_codes_;
    std::string v1_src_token_;
    std::map<bime_lang_t, std::string> v1_tgt_tokens_;
    std::unique_ptr<sentencepiece::SentencePieceProcessor> v1_sp_;
    std::unique_ptr<ctranslate2::Translator> v1_translator_;
};

}  // namespace bime
