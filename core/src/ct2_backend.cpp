#include "ct2_backend.hpp"

#include <ctranslate2/translator.h>
#include <nlohmann/json.hpp>
#include <sentencepiece_processor.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace bime {

namespace {

std::string resolve_path(const fs::path& base_dir, const std::string& raw_path) {
    if (raw_path.empty()) {
        return {};
    }
    fs::path p = fs::u8path(raw_path);
    if (p.is_absolute()) {
        return p.lexically_normal().u8string();
    }
    return (base_dir / p).lexically_normal().u8string();
}

std::unordered_set<std::string> load_ct2_vocab(const fs::path& model_dir) {
    std::unordered_set<std::string> vocab;
    for (const char* name : {"shared_vocabulary.json", "source_vocabulary.json", "vocabulary.json"}) {
        fs::path vocab_path = model_dir / name;
        std::error_code ec;
        if (!fs::is_regular_file(vocab_path, ec)) {
            continue;
        }
        std::ifstream ifs(vocab_path);
        if (!ifs.is_open()) {
            continue;
        }
        nlohmann::json j = nlohmann::json::parse(ifs, nullptr, false);
        if (j.is_discarded()) {
            continue;
        }
        if (j.is_array()) {
            for (const auto& item : j) {
                if (item.is_string()) {
                    vocab.insert(item.get<std::string>());
                }
            }
            return vocab;
        }
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                vocab.insert(it.key());
            }
            return vocab;
        }
    }
    return vocab;
}

std::string resolve_v1_lang_token(const std::unordered_set<std::string>& vocab,
                                  const std::string& lang_code) {
    const std::string wrapped = "__" + lang_code + "__";
    if (vocab.count(wrapped) > 0) {
        return wrapped;
    }
    if (vocab.count(lang_code) > 0) {
        return lang_code;
    }
    return {};
}

bime_lang_t key_to_lang(const std::string& key) {
    if (key == "EN" || key == "en") return BIME_LANG_EN;
    if (key == "JA" || key == "ja") return BIME_LANG_JA;
    if (key == "KO" || key == "ko") return BIME_LANG_KO;
    if (key == "FR" || key == "fr") return BIME_LANG_FR;
    return BIME_LANG_OFF;
}

}  // namespace

Ct2Backend::LoadedModel::LoadedModel() = default;
Ct2Backend::LoadedModel::~LoadedModel() = default;
Ct2Backend::LoadedModel::LoadedModel(LoadedModel&&) noexcept = default;
Ct2Backend::LoadedModel& Ct2Backend::LoadedModel::operator=(LoadedModel&&) noexcept = default;

Ct2Backend::Ct2Backend() = default;

Ct2Backend::~Ct2Backend() {
    unload_all();
}

std::string Ct2Backend::lang_to_key(bime_lang_t lang) {
    switch (lang) {
        case BIME_LANG_EN: return "EN";
        case BIME_LANG_JA: return "JA";
        case BIME_LANG_KO: return "KO";
        case BIME_LANG_FR: return "FR";
        case BIME_LANG_OFF:
        default:
            return "OFF";
    }
}

std::string Ct2Backend::trim_ascii(const std::string& s) {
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

bool Ct2Backend::init(const std::string& assets_root_utf8,
                      const std::string& manifest_path_utf8,
                      std::string* err_msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    unload_all_locked();
    model_specs_.clear();
    routes_.clear();
    v1_tgt_lang_codes_.clear();
    v1_tgt_tokens_.clear();
    initialized_ = false;

    const fs::path assets_root = fs::u8path(assets_root_utf8);
    fs::path manifest_path = manifest_path_utf8.empty()
        ? (assets_root / "models" / "manifest.json")
        : fs::u8path(manifest_path_utf8);
    if (!manifest_path.is_absolute()) {
        manifest_path = assets_root / manifest_path;
    }
    manifest_path = manifest_path.lexically_normal();

    std::ifstream ifs(manifest_path);
    if (!ifs.is_open()) {
        if (err_msg) {
            *err_msg = "Failed to open manifest: " + manifest_path.u8string();
        }
        return false;
    }

    nlohmann::json root;
    try {
        ifs >> root;
    } catch (const std::exception& e) {
        if (err_msg) {
            *err_msg = std::string("Invalid manifest JSON: ") + e.what();
        }
        return false;
    }

    schema_version_ = root.value("schema_version", 1);
    beam_size_ = (std::max)(1, root.value("beam_size", 1));
    intra_threads_ = (std::max)(1, root.value("intra_threads", 4));
    max_decoding_length_ = (std::max)(1, root.value("max_decoding_length", 64));

    const fs::path manifest_dir = manifest_path.parent_path();

    if (schema_version_ == 2) {
        if (!root.contains("models") || !root["models"].is_object() ||
            !root.contains("routes") || !root["routes"].is_object()) {
            if (err_msg) {
                *err_msg = "Manifest schema_version 2 requires 'models' and 'routes' objects";
            }
            return false;
        }

        const auto& models_json = root["models"];
        for (auto it = models_json.begin(); it != models_json.end(); ++it) {
            const auto& m = it.value();
            ModelSpec spec;
            spec.key = it.key();
            spec.model_id = m.value("model_id", spec.key);
            spec.arch = m.value("arch", "marian");
            spec.model_dir_abs = resolve_path(manifest_dir, m.value("model_dir", ""));

            std::string src_spm = m.value("source_spm", "");
            if (src_spm.empty()) {
                src_spm = m.value("spm_model", "");
            }
            std::string tgt_spm = m.value("target_spm", "");
            if (tgt_spm.empty()) {
                tgt_spm = m.value("target_spm_model", src_spm);
            }
            spec.source_spm_abs = resolve_path(manifest_dir, src_spm);
            spec.target_spm_abs = resolve_path(manifest_dir, tgt_spm);
            spec.sha256 = m.value("sha256", "");

            if (spec.model_dir_abs.empty() || spec.source_spm_abs.empty() || spec.target_spm_abs.empty()) {
                if (err_msg) {
                    *err_msg = "Incomplete model spec in manifest v2 for key: " + spec.key;
                }
                return false;
            }
            model_specs_.emplace(spec.key, std::move(spec));
        }

        const auto& routes_json = root["routes"];
        for (auto it = routes_json.begin(); it != routes_json.end(); ++it) {
            bime_lang_t lang = key_to_lang(it.key());
            if (lang == BIME_LANG_OFF || !it.value().is_array()) {
                continue;
            }
            std::vector<std::string> route;
            for (const auto& step : it.value()) {
                if (step.is_string()) {
                    const std::string model_key = step.get<std::string>();
                    if (model_specs_.find(model_key) == model_specs_.end()) {
                        if (err_msg) {
                            *err_msg = "Route references unknown model key: " + model_key;
                        }
                        return false;
                    }
                    route.push_back(model_key);
                }
            }
            if (!route.empty()) {
                routes_[lang] = std::move(route);
            }
        }
    } else if (schema_version_ == 1) {
        v1_model_dir_abs_ = resolve_path(manifest_dir, root.value("model_dir", ""));
        v1_spm_abs_ = resolve_path(manifest_dir, root.value("spm_model", ""));
        v1_src_lang_code_ = root.value("source_lang_code", "");
        if (root.contains("target_lang_codes") && root["target_lang_codes"].is_object()) {
            const auto& codes = root["target_lang_codes"];
            for (auto it = codes.begin(); it != codes.end(); ++it) {
                bime_lang_t lang = key_to_lang(it.key());
                if (lang != BIME_LANG_OFF && it.value().is_string()) {
                    v1_tgt_lang_codes_[lang] = it.value().get<std::string>();
                }
            }
        }
        if (v1_model_dir_abs_.empty() || v1_spm_abs_.empty() || v1_src_lang_code_.empty()) {
            if (err_msg) {
                *err_msg = "Incomplete manifest schema_version 1";
            }
            return false;
        }
    } else {
        if (err_msg) {
            *err_msg = "Unsupported manifest schema_version: " + std::to_string(schema_version_);
        }
        return false;
    }

    initialized_ = true;
    return true;
}

bool Ct2Backend::load_v2_model_locked(const ModelSpec& spec, std::string* err_msg) {
    if (loaded_models_.find(spec.key) != loaded_models_.end()) {
        return true;
    }

    std::error_code ec;
    if (!fs::is_directory(fs::u8path(spec.model_dir_abs), ec)) {
        if (err_msg) {
            *err_msg = "Model directory does not exist: " + spec.model_dir_abs;
        }
        return false;
    }

    auto sp_src = std::make_unique<sentencepiece::SentencePieceProcessor>();
    auto status_src = sp_src->Load(spec.source_spm_abs);
    if (!status_src.ok()) {
        if (err_msg) {
            *err_msg = "Failed to load source SentencePiece '" + spec.source_spm_abs + "': " + status_src.ToString();
        }
        return false;
    }

    auto sp_tgt = std::make_unique<sentencepiece::SentencePieceProcessor>();
    auto status_tgt = sp_tgt->Load(spec.target_spm_abs);
    if (!status_tgt.ok()) {
        if (err_msg) {
            *err_msg = "Failed to load target SentencePiece '" + spec.target_spm_abs + "': " + status_tgt.ToString();
        }
        return false;
    }

    try {
        ctranslate2::ReplicaPoolConfig pool_cfg;
        pool_cfg.num_threads_per_replica = static_cast<size_t>(intra_threads_);
        auto translator = std::make_unique<ctranslate2::Translator>(
            spec.model_dir_abs,
            ctranslate2::Device::CPU,
            ctranslate2::ComputeType::INT8,
            std::vector<int>{0},
            false,
            pool_cfg);

        LoadedModel lm;
        lm.sp_src = std::move(sp_src);
        lm.sp_tgt = std::move(sp_tgt);
        lm.translator = std::move(translator);
        loaded_models_.emplace(spec.key, std::move(lm));
        spdlog::info("Loaded CTranslate2 model '{}' (intra_threads={})", spec.model_id, intra_threads_);
        return true;
    } catch (const std::exception& e) {
        if (err_msg) {
            *err_msg = std::string("CTranslate2 Translator load failed: ") + e.what();
        }
        return false;
    }
}

bool Ct2Backend::ensure_loaded_locked(bime_lang_t lang, std::string* err_msg) {
    if (!initialized_) {
        if (err_msg) *err_msg = "Ct2Backend not initialized";
        return false;
    }
    if (lang == BIME_LANG_OFF) {
        return false;
    }

    if (schema_version_ == 2) {
        auto route_it = routes_.find(lang);
        if (route_it == routes_.end() || route_it->second.empty()) {
            if (err_msg) {
                *err_msg = "No NMT route configured for language " + lang_to_key(lang);
            }
            return false;
        }
        for (const auto& model_key : route_it->second) {
            const auto spec_it = model_specs_.find(model_key);
            if (spec_it == model_specs_.end()) {
                if (err_msg) *err_msg = "Missing model spec: " + model_key;
                return false;
            }
            if (!load_v2_model_locked(spec_it->second, err_msg)) {
                return false;
            }
        }
        return true;
    }

    // Schema v1
    if (v1_translator_ && v1_sp_) {
        return true;
    }

    const auto vocab = load_ct2_vocab(fs::u8path(v1_model_dir_abs_));
    v1_src_token_ = resolve_v1_lang_token(vocab, v1_src_lang_code_);
    if (v1_src_token_.empty()) {
        if (err_msg) *err_msg = "Source language token not found in v1 vocab: " + v1_src_lang_code_;
        return false;
    }
    v1_tgt_tokens_.clear();
    for (const auto& kv : v1_tgt_lang_codes_) {
        const std::string tok = resolve_v1_lang_token(vocab, kv.second);
        if (!tok.empty()) {
            v1_tgt_tokens_[kv.first] = tok;
        }
    }

    auto sp = std::make_unique<sentencepiece::SentencePieceProcessor>();
    auto status = sp->Load(v1_spm_abs_);
    if (!status.ok()) {
        if (err_msg) *err_msg = "Failed to load v1 SentencePiece: " + status.ToString();
        return false;
    }

    try {
        ctranslate2::ReplicaPoolConfig pool_cfg;
        pool_cfg.num_threads_per_replica = static_cast<size_t>(intra_threads_);
        auto translator = std::make_unique<ctranslate2::Translator>(
            v1_model_dir_abs_,
            ctranslate2::Device::CPU,
            ctranslate2::ComputeType::INT8,
            std::vector<int>{0},
            false,
            pool_cfg);
        v1_sp_ = std::move(sp);
        v1_translator_ = std::move(translator);
        return true;
    } catch (const std::exception& e) {
        if (err_msg) *err_msg = std::string("Failed to load v1 CTranslate2 model: ") + e.what();
        return false;
    }
}

bool Ct2Backend::ensure_loaded(bime_lang_t lang, std::string* err_msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    return ensure_loaded_locked(lang, err_msg);
}

void Ct2Backend::on_language_changed(bime_lang_t new_lang) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (new_lang == BIME_LANG_OFF) {
        unload_all_locked();
        return;
    }

    if (schema_version_ == 2) {
        std::unordered_set<std::string> keep;
        auto it = routes_.find(new_lang);
        if (it != routes_.end()) {
            for (const auto& key : it->second) {
                keep.insert(key);
            }
        }
        for (auto mit = loaded_models_.begin(); mit != loaded_models_.end();) {
            if (keep.count(mit->first) == 0) {
                spdlog::info("Unloading unused NMT model '{}' on language switch", mit->first);
                mit = loaded_models_.erase(mit);
            } else {
                ++mit;
            }
        }
    }
}

void Ct2Backend::unload_all_locked() {
    if (!loaded_models_.empty()) {
        spdlog::info("Unloading {} CTranslate2 model(s)", loaded_models_.size());
        loaded_models_.clear();
    }
    v1_translator_.reset();
    v1_sp_.reset();
}

void Ct2Backend::unload_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    unload_all_locked();
}

bool Ct2Backend::is_loaded() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !loaded_models_.empty() || v1_translator_ != nullptr;
}

bool Ct2Backend::run_marian_hop_locked(const std::string& model_key,
                                       const std::vector<std::string>& inputs,
                                       std::vector<std::string>& outputs,
                                       std::string* err_msg) {
    auto it = loaded_models_.find(model_key);
    if (it == loaded_models_.end()) {
        if (err_msg) *err_msg = "Model not loaded: " + model_key;
        return false;
    }

    auto& lm = it->second;
    std::vector<std::vector<std::string>> batch_tokens;
    batch_tokens.reserve(inputs.size());
    for (const auto& text : inputs) {
        std::vector<std::string> pieces;
        auto st = lm.sp_src->Encode(text, &pieces);
        if (!st.ok()) {
            if (err_msg) *err_msg = "SentencePiece encode error: " + st.ToString();
            return false;
        }
        pieces.emplace_back("</s>");
        batch_tokens.push_back(std::move(pieces));
    }

    ctranslate2::TranslationOptions opts;
    opts.beam_size = static_cast<size_t>(beam_size_);
    opts.max_decoding_length = static_cast<size_t>(max_decoding_length_);

    std::vector<ctranslate2::TranslationResult> ct2_results;
    try {
        ct2_results = lm.translator->translate_batch(batch_tokens, opts);
    } catch (const std::exception& e) {
        if (err_msg) *err_msg = std::string("CTranslate2 translate_batch error: ") + e.what();
        return false;
    }

    outputs.clear();
    outputs.reserve(ct2_results.size());
    for (const auto& res : ct2_results) {
        std::vector<std::string> filtered;
        if (!res.hypotheses.empty()) {
            const auto& hyp = res.output();
            filtered.reserve(hyp.size());
            for (const auto& tok : hyp) {
                if (tok != "</s>" && tok != "<s>" && tok != "<pad>") {
                    filtered.push_back(tok);
                }
            }
        }
        std::string decoded;
        auto st = lm.sp_tgt->Decode(filtered, &decoded);
        if (!st.ok()) {
            if (err_msg) *err_msg = "SentencePiece decode error: " + st.ToString();
            return false;
        }
        outputs.push_back(trim_ascii(decoded));
    }

    return true;
}

bool Ct2Backend::translate_batch(bime_lang_t lang,
                                 const std::vector<std::string>& inputs_utf8,
                                 std::vector<std::string>& outputs_utf8,
                                 std::string* err_msg) {
    if (inputs_utf8.empty()) {
        outputs_utf8.clear();
        return true;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_loaded_locked(lang, err_msg)) {
        return false;
    }

    if (schema_version_ == 2) {
        const auto& route = routes_.at(lang);
        std::vector<std::string> current = inputs_utf8;
        std::vector<std::string> next;
        for (const auto& model_key : route) {
            if (!run_marian_hop_locked(model_key, current, next, err_msg)) {
                return false;
            }
            current = std::move(next);
        }
        outputs_utf8 = std::move(current);
        return true;
    }

    // Schema v1 multilingual translation
    auto tgt_it = v1_tgt_tokens_.find(lang);
    if (tgt_it == v1_tgt_tokens_.end()) {
        if (err_msg) *err_msg = "Target language token missing in v1 manifest";
        return false;
    }
    const std::string& tgt_token = tgt_it->second;

    std::vector<std::vector<std::string>> batch_tokens;
    std::vector<std::vector<std::string>> target_prefixes;
    batch_tokens.reserve(inputs_utf8.size());
    target_prefixes.reserve(inputs_utf8.size());

    for (const auto& text : inputs_utf8) {
        std::vector<std::string> pieces;
        auto st = v1_sp_->Encode(text, &pieces);
        if (!st.ok()) {
            if (err_msg) *err_msg = "SentencePiece encode error: " + st.ToString();
            return false;
        }
        std::vector<std::string> full;
        full.reserve(pieces.size() + 2);
        full.push_back(v1_src_token_);
        full.insert(full.end(), std::make_move_iterator(pieces.begin()), std::make_move_iterator(pieces.end()));
        full.emplace_back("</s>");
        batch_tokens.push_back(std::move(full));
        target_prefixes.push_back({tgt_token});
    }

    ctranslate2::TranslationOptions opts;
    opts.beam_size = static_cast<size_t>(beam_size_);
    opts.max_decoding_length = static_cast<size_t>(max_decoding_length_);

    std::vector<ctranslate2::TranslationResult> ct2_results;
    try {
        ct2_results = v1_translator_->translate_batch(batch_tokens, target_prefixes, opts);
    } catch (const std::exception& e) {
        if (err_msg) *err_msg = std::string("CTranslate2 v1 translate_batch error: ") + e.what();
        return false;
    }

    outputs_utf8.clear();
    outputs_utf8.reserve(ct2_results.size());
    for (const auto& res : ct2_results) {
        std::vector<std::string> filtered;
        if (!res.hypotheses.empty()) {
            const auto& hyp = res.output();
            filtered.reserve(hyp.size());
            for (const auto& tok : hyp) {
                if (tok != tgt_token && tok != v1_src_token_ &&
                    tok != "</s>" && tok != "<s>" && tok != "<pad>") {
                    filtered.push_back(tok);
                }
            }
        }
        std::string decoded;
        auto st = v1_sp_->Decode(filtered, &decoded);
        if (!st.ok()) {
            if (err_msg) *err_msg = "SentencePiece v1 decode error: " + st.ToString();
            return false;
        }
        outputs_utf8.push_back(trim_ascii(decoded));
    }
    return true;
}

}  // namespace bime
