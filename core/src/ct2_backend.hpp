#pragma once

#include "nmt_backend.hpp"

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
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

    bool translate_batch(bime_lang_t lang,
                         const std::vector<std::string>& inputs_utf8,
                         std::vector<std::string>& outputs_utf8,
                         std::string* err_msg = nullptr) override;

private:
    struct ModelSpec {
        std::string key;
        std::string model_id;
        std::string arch;
        std::string model_dir_abs;
        std::string source_spm_abs;
        std::string target_spm_abs;
        std::string sha256;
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

    bool ensure_loaded_locked(bime_lang_t lang, std::string* err_msg);
    void unload_all_locked();
    bool load_v2_model_locked(const ModelSpec& spec, std::string* err_msg);
    bool run_marian_hop_locked(const std::string& model_key,
                               const std::vector<std::string>& inputs,
                               std::vector<std::string>& outputs,
                               std::string* err_msg);

    static std::string lang_to_key(bime_lang_t lang);
    static std::string trim_ascii(const std::string& s);

    mutable std::mutex mutex_;
    bool initialized_ = false;
    int schema_version_ = 2;
    int beam_size_ = 1;
    int intra_threads_ = 4;
    int max_decoding_length_ = 64;

    // Schema v2 (per-language / 2-hop pivot MarianMT)
    std::unordered_map<std::string, ModelSpec> model_specs_;
    std::map<bime_lang_t, std::vector<std::string>> routes_;
    std::unordered_map<std::string, LoadedModel> loaded_models_;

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
