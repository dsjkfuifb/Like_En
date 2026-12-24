#include "ct2_backend.hpp"

#include <ctranslate2/translator.h>
#include <nlohmann/json.hpp>
#include <sentencepiece_processor.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <thread>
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

size_t utf8_codepoint_count(std::string_view utf8) {
    size_t count = 0;
    for (unsigned char c : utf8) {
        if ((c & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return count;
}

bool contains_non_ascii(std::string_view utf8) {
    for (unsigned char c : utf8) {
        if (c >= 0x80u) {
            return true;
        }
    }
    return false;
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() &&
           s.compare(0, prefix.size(), prefix) == 0;
}

bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string collapse_and_trim_whitespace(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    bool prev_space = true;  // trims leading whitespace
    size_t i = 0;
    while (i < input.size()) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        // UTF-8 NBSP (U+00A0): C2 A0
        if (c == 0xC2u && i + 1 < input.size() &&
            static_cast<unsigned char>(input[i + 1]) == 0xA0u) {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            i += 2;
            continue;
        }
        // UTF-8 Ideographic space (U+3000): E3 80 80
        if (c == 0xE3u && i + 2 < input.size() &&
            static_cast<unsigned char>(input[i + 1]) == 0x80u &&
            static_cast<unsigned char>(input[i + 2]) == 0x80u) {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            i += 3;
            continue;
        }
        if (is_ascii_ws(static_cast<char>(c))) {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            ++i;
            continue;
        }
        out.push_back(static_cast<char>(c));
        prev_space = false;
        ++i;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

bool source_has_quotes(std::string_view src) {
    static const char* const kQuoteTokens[] = {
        "\"", "'", "\xE2\x80\x9C", "\xE2\x80\x9D",  // “ ”
        "\xE2\x80\x98", "\xE2\x80\x99",              // ‘ ’
        "\xE3\x80\x8C", "\xE3\x80\x8D",              // 「 」
        "\xE3\x80\x8E", "\xE3\x80\x8F",              // 『 』
        "\xE3\x80\x8A", "\xE3\x80\x8B",              // 《 》
    };
    for (const char* q : kQuoteTokens) {
        if (src.find(q) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

bool source_starts_with_dash(std::string_view src) {
    const std::string t = collapse_and_trim_whitespace(src);
    if (t.empty()) {
        return false;
    }
    return starts_with(t, "-") || starts_with(t, "*") ||
           starts_with(t, "\xE2\x80\x93") ||  // –
           starts_with(t, "\xE2\x80\x94") ||  // —
           starts_with(t, "\xE2\x80\xA2");    // •
}

bool source_ends_with_sentence_punct(std::string_view src) {
    const std::string t = collapse_and_trim_whitespace(src);
    if (t.empty()) {
        return false;
    }
    const char last = t.back();
    if (last == '.' || last == '!' || last == '?' || last == ';') {
        return true;
    }
    return ends_with(t, "\xE3\x80\x82") ||  // 。
           ends_with(t, "\xEF\xBC\x81") ||  // ！
           ends_with(t, "\xEF\xBC\x9F") ||  // ？
           ends_with(t, "\xE2\x80\xA6");    // …
}

void replace_all(std::string& s, std::string_view from, std::string_view to) {
    if (from.empty()) {
        return;
    }
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

void fix_english_contraction_spaces(std::string& s) {
    // Common SentencePiece/Marian detokenization artifacts: "don 't", "We 'll", "it 's"
    static const char* const kSuffixes[] = {
        " 't", " 's", " 'm", " 're", " 've", " 'll", " 'd",
        " 'T", " 'S", " 'M", " 'RE", " 'VE", " 'LL", " 'D",
    };
    for (const char* suf : kSuffixes) {
        std::string_view sv(suf);
        replace_all(s, sv, sv.substr(1));
    }
    replace_all(s, " n't", "n't");
    replace_all(s, " N'T", "N'T");
}

void fix_french_elision_spaces(std::string& s) {
    // Fix "l ' intelligence", "l' intelligence", "d ' un", "qu ' il", "c ' est", etc.
    // First remove space before apostrophe when preceded by a single ASCII letter or "qu"/"Qu".
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == ' ' && i + 1 < s.size() && s[i + 1] == '\'' && !out.empty()) {
            const char prev = static_cast<char>(std::tolower(static_cast<unsigned char>(out.back())));
            const bool single_elision =
                (prev == 'l' || prev == 'd' || prev == 'j' || prev == 'n' ||
                 prev == 's' || prev == 'c' || prev == 'm' || prev == 't') &&
                (out.size() == 1 || !std::isalpha(static_cast<unsigned char>(out[out.size() - 2])));
            const bool qu_elision =
                out.size() >= 2 &&
                std::tolower(static_cast<unsigned char>(out[out.size() - 2])) == 'q' &&
                prev == 'u' &&
                (out.size() == 2 || !std::isalpha(static_cast<unsigned char>(out[out.size() - 3])));
            if (single_elision || qu_elision) {
                continue;  // drop space before '\''
            }
        }
        out.push_back(s[i]);
    }
    // Remove space right after elision apostrophe before a letter: "l' intelligence" -> "l'intelligence"
    s.clear();
    s.reserve(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == ' ' && !s.empty() && s.back() == '\'' &&
            i + 1 < out.size() &&
            (std::isalpha(static_cast<unsigned char>(out[i + 1])) ||
             static_cast<unsigned char>(out[i + 1]) >= 0x80u)) {
            if (s.size() >= 2) {
                const char prev = static_cast<char>(std::tolower(static_cast<unsigned char>(s[s.size() - 2])));
                const bool single_elision =
                    (prev == 'l' || prev == 'd' || prev == 'j' || prev == 'n' ||
                     prev == 's' || prev == 'c' || prev == 'm' || prev == 't') &&
                    (s.size() == 2 || !std::isalpha(static_cast<unsigned char>(s[s.size() - 3])));
                const bool qu_elision =
                    s.size() >= 3 &&
                    std::tolower(static_cast<unsigned char>(s[s.size() - 3])) == 'q' &&
                    prev == 'u' &&
                    (s.size() == 3 || !std::isalpha(static_cast<unsigned char>(s[s.size() - 4])));
                if (single_elision || qu_elision) {
                    continue;  // drop space after '\''
                }
            }
        }
        s.push_back(out[i]);
    }
}

bool is_ascii_alpha(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool is_ascii_upper(unsigned char c) {
    return c >= 'A' && c <= 'Z';
}

bool is_ascii_lower(unsigned char c) {
    return c >= 'a' && c <= 'z';
}

bool is_ascii_alnum(unsigned char c) {
    return is_ascii_alpha(c) || (c >= '0' && c <= '9');
}

char to_lower_ascii_char(unsigned char c) {
    return is_ascii_upper(c) ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
}

char to_upper_ascii_char(unsigned char c) {
    return is_ascii_lower(c) ? static_cast<char>(c - 'a' + 'A') : static_cast<char>(c);
}

bool equals_ignore_case_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (to_lower_ascii_char(static_cast<unsigned char>(a[i])) !=
            to_lower_ascii_char(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

void fix_punctuation_spacing(std::string& s, bime_lang_t lang) {
    // Strip space before universal closing punctuation
    for (const char* pat : {" .", " ,", " )", " ]", " }", " %",
                            " \xE3\x80\x82", " \xE3\x80\x81",  // 。 、
                            " \xEF\xBC\x81", " \xEF\xBC\x9F",  // ！ ？
                            " \xEF\xBC\x8C", " \xEF\xBC\x9A",  // ， ：
                            " \xEF\xBC\x9B", " \xEF\xBC\x89",  // ； ）
                            " \xE3\x80\x91", " \xE3\x80\x8D"}) // 】 」
    {
        std::string_view sv(pat);
        replace_all(s, sv, sv.substr(1));
    }
    // French typography permits spaces before ! ? ; :, whereas EN/KO/JA do not.
    if (lang != BIME_LANG_FR) {
        for (const char* pat : {" !", " ?", " ;", " :"}) {
            std::string_view sv(pat);
            replace_all(s, sv, sv.substr(1));
        }
    }
    // Strip space after opening brackets
    replace_all(s, "( ", "(");
    replace_all(s, "[ ", "[");
    replace_all(s, "{ ", "{");
    replace_all(s, "\xEF\xBC\x88 ", "\xEF\xBC\x88");  // （
    replace_all(s, "\xE3\x80\x90 ", "\xE3\x80\x90");  // 【
    replace_all(s, "\xE3\x80\x8C ", "\xE3\x80\x8C");  // 「

    // Ensure a single space after comma/semicolon when immediately followed by an ASCII letter
    // (e.g. "Hello,world" -> "Hello, world", "GitHub,VSCode" -> "GitHub, VSCode") without
    // touching numbers like "1,000".
    if (lang == BIME_LANG_EN || lang == BIME_LANG_FR || lang == BIME_LANG_KO) {
        std::string spaced;
        spaced.reserve(s.size() + 8);
        for (size_t i = 0; i < s.size(); ++i) {
            spaced.push_back(s[i]);
            if ((s[i] == ',' || s[i] == ';') && i + 1 < s.size() &&
                is_ascii_alpha(static_cast<unsigned char>(s[i + 1]))) {
                spaced.push_back(' ');
            } else if ((lang == BIME_LANG_EN || lang == BIME_LANG_FR) &&
                       (s[i] == ')' || s[i] == ']') && i + 1 < s.size() &&
                       is_ascii_alnum(static_cast<unsigned char>(s[i + 1]))) {
                spaced.push_back(' ');
            }
        }
        s = std::move(spaced);
    }

    if (lang == BIME_LANG_EN) {
        fix_english_contraction_spaces(s);
    } else if (lang == BIME_LANG_FR) {
        fix_french_elision_spaces(s);
    } else if (lang == BIME_LANG_JA) {
        // Remove stray spaces adjacent to CJK/Kana/JA punctuation while preserving
        // spaces between consecutive ASCII tokens (e.g. "Visual Studio").
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == ' ' && !out.empty() && i + 1 < s.size()) {
                const bool prev_non_ascii = static_cast<unsigned char>(out.back()) >= 0x80u;
                const bool next_non_ascii = static_cast<unsigned char>(s[i + 1]) >= 0x80u;
                if (prev_non_ascii || next_non_ascii) {
                    continue;
                }
            }
            out.push_back(s[i]);
        }
        s = std::move(out);
    }
}

std::vector<std::string> extract_cased_latin_tokens(std::string_view src) {
    std::vector<std::string> tokens;
    std::unordered_set<std::string> seen;
    size_t i = 0;
    while (i < src.size()) {
        if (!is_ascii_alnum(static_cast<unsigned char>(src[i]))) {
            ++i;
            continue;
        }
        const size_t start = i;
        while (i < src.size() && is_ascii_alnum(static_cast<unsigned char>(src[i]))) {
            ++i;
        }
        std::string_view tok = src.substr(start, i - start);
        if (tok.size() < 2) {
            continue;
        }
        bool has_upper = false;
        for (char ch : tok) {
            if (is_ascii_upper(static_cast<unsigned char>(ch))) {
                has_upper = true;
                break;
            }
        }
        if (!has_upper) {
            continue;
        }
        std::string key(tok);
        if (seen.insert(key).second) {
            tokens.push_back(std::move(key));
        }
    }
    // Longest tokens first so multi-part names (e.g. VSCode) match before shorter subtokens.
    std::sort(tokens.begin(), tokens.end(), [](const std::string& a, const std::string& b) {
        return a.size() > b.size();
    });
    return tokens;
}

void restore_source_latin_tokens(std::string& out, std::string_view source_utf8) {
    const std::vector<std::string> tokens = extract_cased_latin_tokens(source_utf8);
    if (tokens.empty() || out.empty()) {
        return;
    }

    for (const std::string& tok : tokens) {
        // Pass 1: Rejoin CamelCase / mixed-case tech tokens split by a single space
        // (e.g. "vs code" -> "VSCode", "git hub" -> "GitHub", "chat gpt" -> "ChatGPT").
        if (tok.size() >= 4) {
            std::vector<size_t> splits;
            for (size_t sp = 1; sp < tok.size(); ++sp) {
                const bool cur_upper = is_ascii_upper(static_cast<unsigned char>(tok[sp]));
                const bool prev_lower = is_ascii_lower(static_cast<unsigned char>(tok[sp - 1]));
                const bool next_lower =
                    (sp + 1 < tok.size()) && is_ascii_lower(static_cast<unsigned char>(tok[sp + 1]));
                if (cur_upper && (prev_lower || (sp >= 2 && next_lower))) {
                    splits.push_back(sp);
                }
            }
            for (size_t sp : splits) {
                const std::string_view p1(tok.data(), sp);
                const std::string_view p2(tok.data() + sp, tok.size() - sp);
                const size_t pattern_len = tok.size() + 1;
                size_t pos = 0;
                while (pos + pattern_len <= out.size()) {
                    const bool left_ok =
                        (pos == 0) ||
                        (!is_ascii_alnum(static_cast<unsigned char>(out[pos - 1])) &&
                         out[pos - 1] != '\'');
                    const size_t end = pos + pattern_len;
                    const bool right_ok =
                        (end == out.size()) ||
                        !is_ascii_alnum(static_cast<unsigned char>(out[end]));
                    if (left_ok && right_ok &&
                        out[pos + sp] == ' ' &&
                        equals_ignore_case_ascii(std::string_view(out.data() + pos, sp), p1) &&
                        equals_ignore_case_ascii(std::string_view(out.data() + pos + sp + 1, p2.size()), p2)) {
                        out.replace(pos, pattern_len, tok);
                        pos += tok.size();
                    } else {
                        ++pos;
                    }
                }
            }
        }

        // Pass 2: Restore exact source casing for whole-word matches
        // (e.g. "python" -> "Python", "api" -> "API", "chatgpt" -> "ChatGPT").
        // Skip matches immediately preceded by '\'' so French "j'ai" is never altered to "j'AI".
        size_t pos = 0;
        while (pos + tok.size() <= out.size()) {
            const bool left_ok =
                (pos == 0) ||
                (!is_ascii_alnum(static_cast<unsigned char>(out[pos - 1])) &&
                 out[pos - 1] != '\'');
            const size_t end = pos + tok.size();
            const bool right_ok =
                (end == out.size()) ||
                !is_ascii_alnum(static_cast<unsigned char>(out[end]));
            if (left_ok && right_ok &&
                equals_ignore_case_ascii(std::string_view(out.data() + pos, tok.size()), tok)) {
                out.replace(pos, tok.size(), tok);
                pos += tok.size();
            } else {
                ++pos;
            }
        }
    }
}

bool is_camel_case_or_dotted_word(std::string_view s, size_t start) {
    // Preserve intentional lowercase-leading identifiers like "iPhone", "iPad", "macOS", "node.js".
    size_t i = start;
    while (i < s.size() &&
           (is_ascii_alnum(static_cast<unsigned char>(s[i])) || s[i] == '.')) {
        if (i > start && is_ascii_upper(static_cast<unsigned char>(s[i]))) {
            return true;
        }
        if (s[i] == '.' && i + 1 < s.size() &&
            is_ascii_alpha(static_cast<unsigned char>(s[i + 1]))) {
            return true;
        }
        ++i;
    }
    return false;
}

size_t skip_leading_delimiters(std::string_view s, size_t pos) {
    while (pos < s.size()) {
        if (s[pos] == '"' || s[pos] == '\'' || s[pos] == '(' || s[pos] == '[') {
            ++pos;
            continue;
        }
        if (pos + 2 < s.size() &&
            static_cast<unsigned char>(s[pos]) == 0xE2u &&
            static_cast<unsigned char>(s[pos + 1]) == 0x80u &&
            static_cast<unsigned char>(s[pos + 2]) == 0x9Cu) {  // “
            pos += 3;
            continue;
        }
        if (pos + 1 < s.size() &&
            static_cast<unsigned char>(s[pos]) == 0xC2u &&
            static_cast<unsigned char>(s[pos + 1]) == 0xABu) {  // «
            pos += 2;
            continue;
        }
        break;
    }
    return pos;
}

void capitalize_english_pronoun_i(std::string& s) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != 'i') {
            continue;
        }
        const bool left_ok =
            (i == 0) ||
            (!is_ascii_alnum(static_cast<unsigned char>(s[i - 1])) &&
             s[i - 1] != '\'' && s[i - 1] != '-' && s[i - 1] != '.');
        const bool right_ok =
            (i + 1 == s.size()) ||
            (!is_ascii_alnum(static_cast<unsigned char>(s[i + 1])) &&
             s[i + 1] != '.' && s[i + 1] != '-');
        if (!left_ok || !right_ok) {
            continue;
        }
        // Only capitalize standalone "i" when part of a clause (followed by space/contraction/punct,
        // or preceded by space/punct in a multi-word phrase) — never turn isolated 1-char "i" into "I".
        const bool has_clause_context =
            (i + 1 < s.size() && (s[i + 1] == ' ' || s[i + 1] == '\'' ||
                                  s[i + 1] == ',' || s[i + 1] == '.' ||
                                  s[i + 1] == '?' || s[i + 1] == '!')) ||
            (i > 0 && s[i - 1] == ' ');
        if (has_clause_context) {
            s[i] = 'I';
        }
    }
}

bool ends_with_known_abbreviation(std::string_view s) {
    if (s.size() >= 3 && s[s.size() - 1] == '.' && s[s.size() - 3] == '.') {
        // Dotted abbreviation like "p.m.", "a.m.", "U.S.", "e.g.", "i.e."
        return true;
    }
    // Extract last whitespace-delimited token
    const size_t sp = s.find_last_of(' ');
    const std::string_view last = (sp == std::string_view::npos) ? s : s.substr(sp + 1);
    std::string lower;
    lower.reserve(last.size());
    for (char c : last) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    static const std::unordered_set<std::string> kAbbrs = {
        "dr.", "mr.", "mrs.", "ms.", "st.", "jr.", "sr.",
        "vs.", "etc.", "no.", "inc.", "ltd.", "co.", "prof.",
        "fig.", "vol.", "approx.", "dept.", "est.", "min.", "max."
    };
    return kAbbrs.count(lower) > 0;
}

size_t count_space_words(std::string_view s) {
    size_t words = 0;
    bool in_word = false;
    for (char c : s) {
        if (c == ' ') {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            ++words;
        }
    }
    return words;
}

void polish_sentence_capitalization(std::string& out,
                                    bime_lang_t lang,
                                    std::string_view source_utf8,
                                    bool strip_short_period) {
    if (out.empty() || (lang != BIME_LANG_EN && lang != BIME_LANG_FR)) {
        return;
    }

    if (lang == BIME_LANG_EN) {
        capitalize_english_pronoun_i(out);
    }

    const size_t word_count = count_space_words(out);
    const bool ends_with_period =
        out.back() == '.' &&
        !(out.size() >= 2 && out[out.size() - 2] == '.') &&
        !ends_with_known_abbreviation(out);
    const bool has_terminal_punct =
        out.back() == '!' || out.back() == '?' ||
        (ends_with_period && (strip_short_period || source_ends_with_sentence_punct(source_utf8)));

    const bool is_sentence_like = (word_count >= 4) || has_terminal_punct;
    if (!is_sentence_like) {
        return;
    }

    const size_t first_idx = skip_leading_delimiters(out, 0);
    if (first_idx < out.size() &&
        is_ascii_lower(static_cast<unsigned char>(out[first_idx])) &&
        !is_camel_case_or_dotted_word(out, first_idx)) {
        out[first_idx] = to_upper_ascii_char(static_cast<unsigned char>(out[first_idx]));
    }

    // Capitalize first letter of subsequent sentences after ". ", "! ", "? ".
    for (size_t i = 0; i + 2 < out.size(); ++i) {
        const char ch = out[i];
        if ((ch == '.' || ch == '!' || ch == '?') && out[i + 1] == ' ') {
            if (ch == '.') {
                if (i > 0 && out[i - 1] == '.') {
                    continue;  // ellipsis
                }
                if (ends_with_known_abbreviation(std::string_view(out.data(), i + 1))) {
                    continue;
                }
            }
            const size_t next_idx = skip_leading_delimiters(out, i + 2);
            if (next_idx < out.size() &&
                is_ascii_lower(static_cast<unsigned char>(out[next_idx])) &&
                !is_camel_case_or_dotted_word(out, next_idx)) {
                out[next_idx] = to_upper_ascii_char(static_cast<unsigned char>(out[next_idx]));
            }
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// PivotLru implementation
// ---------------------------------------------------------------------------

bool Ct2Backend::PivotLru::get(std::string_view key, int min_beam, std::string& out) {
    if (capacity == 0 || key.empty()) {
        return false;
    }
    auto it = index.find(key);
    if (it == index.end() || it->second->beam_size < min_beam) {
        return false;
    }
    if (it->second != items.begin()) {
        items.splice(items.begin(), items, it->second);
    }
    out = it->second->value;
    return true;
}

void Ct2Backend::PivotLru::put(std::string_view key, std::string_view value, int beam_size) {
    if (capacity == 0 || key.empty() || value.empty()) {
        return;
    }
    auto it = index.find(key);
    if (it != index.end()) {
        if (beam_size >= it->second->beam_size) {
            it->second->value.assign(value.data(), value.size());
            it->second->beam_size = beam_size;
        }
        if (it->second != items.begin()) {
            items.splice(items.begin(), items, it->second);
        }
        return;
    }
    while (items.size() >= capacity) {
        const auto& lru = items.back();
        index.erase(std::string_view(lru.key));
        items.pop_back();
    }
    items.push_front(PivotEntry{std::string(key), std::string(value), beam_size});
    const auto head = items.begin();
    index.emplace(std::string_view(head->key), head);
}

void Ct2Backend::PivotLru::clear() {
    index.clear();
    items.clear();
}

void Ct2Backend::PivotLru::set_capacity(size_t cap) {
    capacity = cap;
    if (capacity == 0) {
        clear();
        return;
    }
    while (items.size() > capacity) {
        const auto& lru = items.back();
        index.erase(std::string_view(lru.key));
        items.pop_back();
    }
}

// ---------------------------------------------------------------------------
// Ct2Backend implementation
// ---------------------------------------------------------------------------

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
    while (start < s.size() && is_ascii_ws(s[start])) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && is_ascii_ws(s[end - 1])) {
        --end;
    }
    return s.substr(start, end - start);
}

size_t Ct2Backend::compute_dynamic_max_length(
    const std::vector<std::string>& inputs_utf8,
    const std::vector<std::vector<std::string>>& batch_tokens,
    size_t max_cap) {
    if (max_cap <= 1) {
        return 1;
    }
    const size_t min_floor = (std::min)(static_cast<size_t>(16), max_cap);
    size_t required = min_floor;
    const size_t count = (std::min)(inputs_utf8.size(), batch_tokens.size());
    for (size_t i = 0; i < count; ++i) {
        const size_t sp_len = batch_tokens[i].empty() ? 0 : (batch_tokens[i].size() - 1);
        const size_t units = contains_non_ascii(inputs_utf8[i])
            ? utf8_codepoint_count(inputs_utf8[i])
            : sp_len;
        const size_t item_max = (std::max)(min_floor, units * 3 + 8);
        required = (std::max)(required, item_max);
    }
    return (std::min)(max_cap, required);
}

std::string Ct2Backend::post_process_output(
    bime_lang_t lang,
    const std::string& source_utf8,
    const std::string& raw_output_utf8,
    bool strip_short_period) {
    std::string out = collapse_and_trim_whitespace(raw_output_utf8);
    if (out.empty()) {
        return out;
    }

    // 1. Strip stray leading list markers / dashes if source doesn't start with one.
    if (!source_starts_with_dash(source_utf8)) {
        bool stripped = true;
        while (stripped && !out.empty()) {
            stripped = false;
            static const char* const kPrefixes[] = {
                "-- ", "- ", "\xE2\x80\x94 ", "\xE2\x80\x93 ", "\xE2\x80\xA2 ", "* ",
                "--", "\xE2\x80\x94", "\xE2\x80\x93", "\xE2\x80\xA2",
            };
            for (const char* pfx : kPrefixes) {
                const std::string_view sv(pfx);
                if (starts_with(out, sv) && out.size() > sv.size()) {
                    out = collapse_and_trim_whitespace(out.substr(sv.size()));
                    stripped = true;
                    break;
                }
            }
        }
    }

    // 2. Strip stray wrapping or unmatched quotes when source contains no quotes.
    if (!source_has_quotes(source_utf8) && !out.empty()) {
        bool changed = true;
        while (changed && !out.empty()) {
            changed = false;
            if (out.size() >= 2 &&
                ((out.front() == '"' && out.back() == '"') ||
                 (out.front() == '\'' && out.back() == '\''))) {
                out = collapse_and_trim_whitespace(out.substr(1, out.size() - 2));
                changed = true;
                continue;
            }
            if (starts_with(out, "\xE2\x80\x9C") && ends_with(out, "\xE2\x80\x9D") && out.size() > 6) {
                out = collapse_and_trim_whitespace(out.substr(3, out.size() - 6));
                changed = true;
                continue;
            }
            if (starts_with(out, "\xC2\xAB") && ends_with(out, "\xC2\xBB") && out.size() > 4) {
                out = collapse_and_trim_whitespace(out.substr(2, out.size() - 4));
                changed = true;
                continue;
            }
            // Unmatched single leading/trailing double quote
            const size_t dq_count = static_cast<size_t>(std::count(out.begin(), out.end(), '"'));
            if (dq_count == 1) {
                if (out.front() == '"') {
                    out = collapse_and_trim_whitespace(out.substr(1));
                    changed = true;
                    continue;
                }
                if (out.back() == '"') {
                    out = collapse_and_trim_whitespace(out.substr(0, out.size() - 1));
                    changed = true;
                    continue;
                }
            }
            // Unmatched leading single quote
            const size_t sq_count = static_cast<size_t>(std::count(out.begin(), out.end(), '\''));
            if (sq_count == 1 && out.front() == '\'') {
                out = collapse_and_trim_whitespace(out.substr(1));
                changed = true;
                continue;
            }
        }
    }

    // 3. Fix Marian/SentencePiece punctuation, contraction/elision, and mixed CJK/ASCII spacing.
    fix_punctuation_spacing(out, lang);
    out = collapse_and_trim_whitespace(out);

    // Re-strip unmatched leading/trailing quote that may have been exposed after punctuation cleanup.
    if (!source_has_quotes(source_utf8) && out.size() >= 2 &&
        out.front() == '"' && out.back() == '"') {
        out = collapse_and_trim_whitespace(out.substr(1, out.size() - 2));
    }

    // 4. Preserve mixed CN/EN Latin tokens from source (rejoin split CamelCase & restore exact casing).
    restore_source_latin_tokens(out, source_utf8);

    // 5. Strip trailing period on short <=3-word non-sentence phrases when source has no punctuation.
    if (strip_short_period && !out.empty() && !source_ends_with_sentence_punct(source_utf8)) {
        if (lang == BIME_LANG_JA) {
            const std::string_view kJaPeriod("\xE3\x80\x82");  // 。
            if (ends_with(out, kJaPeriod)) {
                const size_t first_pos = out.find(kJaPeriod);
                const bool single_clause = (first_pos == out.size() - kJaPeriod.size());
                if (single_clause && utf8_codepoint_count(out) <= 8) {
                    out.erase(out.size() - kJaPeriod.size());
                }
            }
        } else if (out.back() == '.') {
            const bool is_ellipsis = (out.size() >= 2 && out[out.size() - 2] == '.');
            if (!is_ellipsis &&
                !ends_with_known_abbreviation(out) &&
                count_space_words(out) <= 3) {
                out.pop_back();
            }
        }
    }

    // 6. Polish sentence capitalization for multi-word English/French sentences while
    //    keeping short 1-3 word dictionary/noun/verb phrases natural lowercase.
    polish_sentence_capitalization(out, lang, source_utf8, strip_short_period);

    return collapse_and_trim_whitespace(out);
}

bool Ct2Backend::init(const std::string& assets_root_utf8,
                      const std::string& manifest_path_utf8,
                      std::string* err_msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    unload_all_locked();
    model_specs_.clear();
    routes_.clear();
    route_beam_sizes_.clear();
    v1_tgt_lang_codes_.clear();
    v1_tgt_tokens_.clear();
    pivot_cache_.clear();
    availability_cache_.clear();
    missing_model_logged_.clear();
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
    int requested_threads = (std::max)(1, root.value("intra_threads", 4));
    const unsigned int hw_threads = std::thread::hardware_concurrency();
    if (hw_threads > 0) {
        requested_threads = (std::min)(requested_threads, static_cast<int>(hw_threads));
    }
    intra_threads_ = requested_threads;
    max_decoding_length_ = (std::max)(1, root.value("max_decoding_length", 64));
    repetition_penalty_ = root.value("repetition_penalty", 1.15f);
    if (repetition_penalty_ < 1.0f) {
        repetition_penalty_ = 1.0f;
    }
    no_repeat_ngram_size_ = static_cast<size_t>((std::max)(0, root.value("no_repeat_ngram_size", 3)));
    disable_unk_ = root.value("disable_unk", true);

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
            spec.beam_size_override = (std::max)(0, m.value("beam_size", 0));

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

        if (root.contains("route_beam_sizes") && root["route_beam_sizes"].is_object()) {
            const auto& rbs_json = root["route_beam_sizes"];
            for (auto it = rbs_json.begin(); it != rbs_json.end(); ++it) {
                bime_lang_t lang = key_to_lang(it.key());
                if (lang == BIME_LANG_OFF || !it.value().is_array()) {
                    continue;
                }
                std::vector<int> beams;
                for (const auto& step : it.value()) {
                    if (step.is_number_integer()) {
                        beams.push_back((std::max)(1, step.get<int>()));
                    }
                }
                if (!beams.empty()) {
                    route_beam_sizes_[lang] = std::move(beams);
                }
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

bool Ct2Backend::is_model_present_on_disk_locked(const ModelSpec& spec) const {
    if (loaded_models_.find(spec.key) != loaded_models_.end()) {
        return true;
    }
    std::error_code ec;
    return fs::is_directory(fs::u8path(spec.model_dir_abs), ec) &&
           fs::is_regular_file(fs::u8path(spec.source_spm_abs), ec) &&
           fs::is_regular_file(fs::u8path(spec.target_spm_abs), ec);
}

bool Ct2Backend::is_language_available_locked(bime_lang_t lang) const {
    if (!initialized_ || lang == BIME_LANG_OFF) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    auto cached_it = availability_cache_.find(lang);
    if (cached_it != availability_cache_.end()) {
        if (cached_it->second.available) {
            // Re-verify quickly if not currently loaded in memory
            if (schema_version_ == 2) {
                auto rit = routes_.find(lang);
                if (rit != routes_.end()) {
                    bool all_loaded = true;
                    for (const auto& key : rit->second) {
                        if (loaded_models_.find(key) == loaded_models_.end()) {
                            all_loaded = false;
                            break;
                        }
                    }
                    if (all_loaded) {
                        return true;
                    }
                }
            } else if (v1_translator_ != nullptr) {
                return true;
            }
        }
        // Negative (missing pack) or unloaded positive entries are cached briefly (3s)
        // to avoid per-keystroke filesystem stats while still detecting newly downloaded packs.
        if (now - cached_it->second.checked_at < std::chrono::seconds(3)) {
            return cached_it->second.available;
        }
    }

    bool ok = false;
    if (schema_version_ == 2) {
        auto route_it = routes_.find(lang);
        if (route_it != routes_.end() && !route_it->second.empty()) {
            ok = true;
            for (const auto& key : route_it->second) {
                auto spec_it = model_specs_.find(key);
                if (spec_it == model_specs_.end() || !is_model_present_on_disk_locked(spec_it->second)) {
                    ok = false;
                    break;
                }
            }
        }
    } else {
        std::error_code ec;
        ok = (v1_translator_ != nullptr) ||
             (fs::is_directory(fs::u8path(v1_model_dir_abs_), ec) &&
              fs::is_regular_file(fs::u8path(v1_spm_abs_), ec));
    }

    availability_cache_[lang] = AvailabilityCacheEntry{ok, now};
    if (ok && schema_version_ == 2) {
        auto route_it = routes_.find(lang);
        if (route_it != routes_.end()) {
            for (const auto& key : route_it->second) {
                missing_model_logged_.erase(key);
            }
        }
    }
    return ok;
}

void Ct2Backend::log_missing_models_once_locked(bime_lang_t lang) const {
    if (schema_version_ == 2) {
        auto route_it = routes_.find(lang);
        if (route_it == routes_.end()) {
            return;
        }
        for (const auto& key : route_it->second) {
            auto spec_it = model_specs_.find(key);
            if (spec_it != model_specs_.end() && !is_model_present_on_disk_locked(spec_it->second)) {
                if (missing_model_logged_.insert(key).second) {
                    spdlog::info(
                        "Optional NMT model '{}' ({}) is not installed on disk; "
                        "language {} will use Tier 1 dictionary fallback.",
                        spec_it->second.model_id,
                        spec_it->second.model_dir_abs,
                        lang_to_key(lang));
                }
            }
        }
    } else if (missing_model_logged_.insert("__v1__").second) {
        spdlog::info(
            "NMT model directory '{}' is not installed on disk; using Tier 1 dictionary fallback.",
            v1_model_dir_abs_);
    }
}

bool Ct2Backend::is_language_available(bime_lang_t lang) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool avail = is_language_available_locked(lang);
    if (!avail && initialized_ && lang != BIME_LANG_OFF) {
        log_missing_models_once_locked(lang);
    }
    return avail;
}

void Ct2Backend::set_pivot_cache_capacity(size_t capacity) {
    std::lock_guard<std::mutex> lock(mutex_);
    pivot_cache_.set_capacity(capacity);
}

bool Ct2Backend::load_v2_model_locked(const ModelSpec& spec, std::string* err_msg) {
    if (loaded_models_.find(spec.key) != loaded_models_.end()) {
        return true;
    }

    if (!is_model_present_on_disk_locked(spec)) {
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
        missing_model_logged_.erase(spec.key);
        spdlog::info("Loaded CTranslate2 model '{}' (intra_threads={}, beam_size={})",
                     spec.model_id,
                     intra_threads_,
                     spec.beam_size_override > 0 ? spec.beam_size_override : beam_size_);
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

    std::error_code ec;
    if (!fs::is_directory(fs::u8path(v1_model_dir_abs_), ec)) {
        if (err_msg) *err_msg = "v1 model directory does not exist: " + v1_model_dir_abs_;
        return false;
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
    // Invalidate availability cache on switch so newly installed language packs are detected immediately.
    availability_cache_.clear();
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
                                       bool use_pivot_cache,
                                       int route_beam_override,
                                       std::string* err_msg) {
    outputs.assign(inputs.size(), "");

    const auto spec_it = model_specs_.find(model_key);
    if (spec_it == model_specs_.end()) {
        if (err_msg) *err_msg = "Missing model spec: " + model_key;
        return false;
    }
    const int eff_beam = (route_beam_override > 0)
        ? route_beam_override
        : ((spec_it->second.beam_size_override > 0)
               ? spec_it->second.beam_size_override
               : beam_size_);

    // Step 1: Check pivot cache (for zh-en) and deduplicate unique cache-miss inputs.
    std::vector<std::string> unique_inputs;
    unique_inputs.reserve(inputs.size());
    std::unordered_map<std::string_view, size_t> unique_pos;
    std::vector<int> slot_to_unique(inputs.size(), -1);

    for (size_t i = 0; i < inputs.size(); ++i) {
        if (inputs[i].empty()) {
            continue;
        }
        if (use_pivot_cache && pivot_cache_.get(inputs[i], eff_beam, outputs[i])) {
            continue;
        }
        auto it = unique_pos.find(inputs[i]);
        if (it != unique_pos.end()) {
            slot_to_unique[i] = static_cast<int>(it->second);
            continue;
        }
        const size_t uidx = unique_inputs.size();
        unique_inputs.push_back(inputs[i]);
        unique_pos.emplace(std::string_view(inputs[i]), uidx);
        slot_to_unique[i] = static_cast<int>(uidx);
    }

    // All inputs served from pivot cache or empty!
    if (unique_inputs.empty()) {
        return true;
    }

    // Step 2: Lazily load only the hop model actually needed.
    if (!load_v2_model_locked(spec_it->second, err_msg)) {
        return false;
    }

    auto it = loaded_models_.find(model_key);
    if (it == loaded_models_.end()) {
        if (err_msg) *err_msg = "Model not loaded: " + model_key;
        return false;
    }

    auto& lm = it->second;
    std::vector<std::vector<std::string>> batch_tokens;
    batch_tokens.reserve(unique_inputs.size());
    for (const auto& text : unique_inputs) {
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
    opts.beam_size = static_cast<size_t>(eff_beam);
    opts.max_decoding_length = compute_dynamic_max_length(
        unique_inputs, batch_tokens, static_cast<size_t>(max_decoding_length_));
    opts.repetition_penalty = repetition_penalty_;
    opts.no_repeat_ngram_size = no_repeat_ngram_size_;
    opts.disable_unk = disable_unk_;

    std::vector<ctranslate2::TranslationResult> ct2_results;
    try {
        ct2_results = lm.translator->translate_batch(batch_tokens, opts);
    } catch (const std::exception& e) {
        if (err_msg) *err_msg = std::string("CTranslate2 translate_batch error: ") + e.what();
        return false;
    }

    std::vector<std::string> unique_outputs;
    unique_outputs.reserve(ct2_results.size());
    for (size_t u = 0; u < ct2_results.size(); ++u) {
        const auto& res = ct2_results[u];
        std::vector<std::string> filtered;
        if (!res.hypotheses.empty()) {
            const auto& hyp = res.output();
            filtered.reserve(hyp.size());
            for (const auto& tok : hyp) {
                if (tok != "</s>" && tok != "<s>" && tok != "<pad>" && tok != "<unk>") {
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
        // Clean basic artifacts on intermediate zh-en pivot without stripping sentence periods.
        std::string cleaned = use_pivot_cache
            ? post_process_output(BIME_LANG_EN, unique_inputs[u], decoded, /*strip_short_period=*/false)
            : collapse_and_trim_whitespace(decoded);
        if (use_pivot_cache && !cleaned.empty()) {
            pivot_cache_.put(unique_inputs[u], cleaned, eff_beam);
        }
        unique_outputs.push_back(std::move(cleaned));
    }

    for (size_t i = 0; i < inputs.size(); ++i) {
        const int uidx = slot_to_unique[i];
        if (uidx >= 0 && static_cast<size_t>(uidx) < unique_outputs.size()) {
            outputs[i] = unique_outputs[static_cast<size_t>(uidx)];
        }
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
    if (!initialized_ || lang == BIME_LANG_OFF) {
        if (err_msg) *err_msg = "Ct2Backend not initialized or language OFF";
        return false;
    }

    // Graceful degradation for slim installer / on-demand language packs:
    // if optional model folder is absent on disk, log once and return empty NMT fallback cleanly.
    if (!is_language_available_locked(lang)) {
        log_missing_models_once_locked(lang);
        outputs_utf8.assign(inputs_utf8.size(), "");
        return true;
    }

    if (schema_version_ == 2) {
        const auto& route = routes_.at(lang);
        const auto rbs_it = route_beam_sizes_.find(lang);
        std::vector<std::string> current = inputs_utf8;
        std::vector<std::string> next;
        for (size_t hop = 0; hop < route.size(); ++hop) {
            const std::string& model_key = route[hop];
            const bool use_pivot_cache = (hop == 0 && model_key == "zh-en");
            int hop_beam = 0;
            if (rbs_it != route_beam_sizes_.end() && hop < rbs_it->second.size()) {
                hop_beam = rbs_it->second[hop];
            }
            if (!run_marian_hop_locked(model_key, current, next, use_pivot_cache, hop_beam, err_msg)) {
                return false;
            }
            current = std::move(next);
        }
        outputs_utf8.resize(inputs_utf8.size());
        for (size_t i = 0; i < inputs_utf8.size(); ++i) {
            outputs_utf8[i] = post_process_output(
                lang, inputs_utf8[i], current[i], /*strip_short_period=*/true);
        }
        return true;
    }

    // Schema v1 multilingual translation (with batch deduplication + dynamic decoding cap)
    if (!ensure_loaded_locked(lang, err_msg)) {
        return false;
    }

    auto tgt_it = v1_tgt_tokens_.find(lang);
    if (tgt_it == v1_tgt_tokens_.end()) {
        if (err_msg) *err_msg = "Target language token missing in v1 manifest";
        return false;
    }
    const std::string& tgt_token = tgt_it->second;

    outputs_utf8.assign(inputs_utf8.size(), "");
    std::vector<std::string> unique_inputs;
    unique_inputs.reserve(inputs_utf8.size());
    std::unordered_map<std::string_view, size_t> unique_pos;
    std::vector<int> slot_to_unique(inputs_utf8.size(), -1);
    for (size_t i = 0; i < inputs_utf8.size(); ++i) {
        if (inputs_utf8[i].empty()) {
            continue;
        }
        auto it = unique_pos.find(inputs_utf8[i]);
        if (it != unique_pos.end()) {
            slot_to_unique[i] = static_cast<int>(it->second);
            continue;
        }
        const size_t uidx = unique_inputs.size();
        unique_inputs.push_back(inputs_utf8[i]);
        unique_pos.emplace(std::string_view(inputs_utf8[i]), uidx);
        slot_to_unique[i] = static_cast<int>(uidx);
    }
    if (unique_inputs.empty()) {
        return true;
    }

    std::vector<std::vector<std::string>> batch_tokens;
    std::vector<std::vector<std::string>> target_prefixes;
    batch_tokens.reserve(unique_inputs.size());
    target_prefixes.reserve(unique_inputs.size());

    for (const auto& text : unique_inputs) {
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
    opts.max_decoding_length = compute_dynamic_max_length(
        unique_inputs, batch_tokens, static_cast<size_t>(max_decoding_length_));
    opts.repetition_penalty = repetition_penalty_;
    opts.no_repeat_ngram_size = no_repeat_ngram_size_;
    opts.disable_unk = disable_unk_;

    std::vector<ctranslate2::TranslationResult> ct2_results;
    try {
        ct2_results = v1_translator_->translate_batch(batch_tokens, target_prefixes, opts);
    } catch (const std::exception& e) {
        if (err_msg) *err_msg = std::string("CTranslate2 v1 translate_batch error: ") + e.what();
        return false;
    }

    std::vector<std::string> unique_outputs;
    unique_outputs.reserve(ct2_results.size());
    for (size_t u = 0; u < ct2_results.size(); ++u) {
        const auto& res = ct2_results[u];
        std::vector<std::string> filtered;
        if (!res.hypotheses.empty()) {
            const auto& hyp = res.output();
            filtered.reserve(hyp.size());
            for (const auto& tok : hyp) {
                if (tok != tgt_token && tok != v1_src_token_ &&
                    tok != "</s>" && tok != "<s>" && tok != "<pad>" && tok != "<unk>") {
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
        unique_outputs.push_back(post_process_output(lang, unique_inputs[u], decoded, true));
    }

    for (size_t i = 0; i < inputs_utf8.size(); ++i) {
        const int uidx = slot_to_unique[i];
        if (uidx >= 0 && static_cast<size_t>(uidx) < unique_outputs.size()) {
            outputs_utf8[i] = unique_outputs[static_cast<size_t>(uidx)];
        }
    }
    return true;
}

}  // namespace bime
