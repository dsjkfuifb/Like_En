#include "bilingual_layout.hpp"

#include <algorithm>
#include <cmath>

namespace bime {

namespace {

float SrgbChannelToLinear(float c) {
    return (c <= 0.03928f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float ComputeLuminance(float r, float g, float b) {
    return 0.2126f * SrgbChannelToLinear(r) +
           0.7152f * SrgbChannelToLinear(g) +
           0.0722f * SrgbChannelToLinear(b);
}

HRESULT CreateMultiScriptFallback(IDWriteFactory2* factory,
                                  const std::wstring& primary_font_face,
                                  IDWriteFontFallback** out_fallback) {
    if (!factory || !out_fallback) {
        return E_INVALIDARG;
    }
    *out_fallback = nullptr;

    Microsoft::WRL::ComPtr<IDWriteFontFallback> sys_fallback;
    HRESULT hr = factory->GetSystemFontFallback(sys_fallback.GetAddressOf());
    if (FAILED(hr)) {
        return hr;
    }

    Microsoft::WRL::ComPtr<IDWriteFontFallbackBuilder> builder;
    hr = factory->CreateFontFallbackBuilder(builder.GetAddressOf());
    if (FAILED(hr)) {
        return hr;
    }

    // 1. Latin & French accented characters -> Segoe UI first.
    {
        const DWRITE_UNICODE_RANGE latin_range = {0x0000, 0x024F};
        const WCHAR* latin_fonts[] = {L"Segoe UI", L"Microsoft YaHei UI"};
        builder->AddMapping(&latin_range, 1, latin_fonts, 2);
    }
    // 2. Japanese Kana -> Yu Gothic UI.
    {
        const DWRITE_UNICODE_RANGE jp_ranges[] = {{0x3040, 0x30FF}, {0x31F0, 0x31FF}};
        const WCHAR* jp_fonts[] = {L"Yu Gothic UI", L"Microsoft YaHei UI"};
        builder->AddMapping(jp_ranges, 2, jp_fonts, 2);
    }
    // 3. Korean Hangul -> Malgun Gothic.
    {
        const DWRITE_UNICODE_RANGE ko_ranges[] = {
            {0x1100, 0x11FF}, {0x3130, 0x318F}, {0xAC00, 0xD7AF}};
        const WCHAR* ko_fonts[] = {L"Malgun Gothic", L"Segoe UI"};
        builder->AddMapping(ko_ranges, 3, ko_fonts, 2);
    }
    // 4. General CJK & full Unicode chain matching PROJECT_MASTER_PLAN §6.2.
    {
        const DWRITE_UNICODE_RANGE all_range = {0x0000, 0x10FFFF};
        if (!primary_font_face.empty()) {
            const WCHAR* chain[] = {
                L"Microsoft YaHei UI",
                L"Segoe UI",
                L"Yu Gothic UI",
                L"Malgun Gothic",
                primary_font_face.c_str()};
            builder->AddMapping(&all_range, 1, chain, 5);
        } else {
            const WCHAR* chain[] = {
                L"Microsoft YaHei UI",
                L"Segoe UI",
                L"Yu Gothic UI",
                L"Malgun Gothic"};
            builder->AddMapping(&all_range, 1, chain, 4);
        }
    }

    if (sys_fallback) {
        builder->AddMappings(sys_fallback.Get());
    }
    return builder->CreateFontFallback(out_fallback);
}

}  // namespace

D2D1_COLOR_F RgbToD2DColorF(uint32_t rgb, float alpha) {
    const float r = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(rgb & 0xFFu) / 255.0f;
    return D2D1::ColorF(r, g, b, alpha);
}

D2D1_COLOR_F WeaselColorToD2DColorF(uint32_t abgr) {
    const float a = static_cast<float>((abgr >> 24) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((abgr >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((abgr >> 8) & 0xFFu) / 255.0f;
    const float r = static_cast<float>(abgr & 0xFFu) / 255.0f;
    return D2D1::ColorF(r, g, b, a);
}

uint32_t RgbToWeaselColor(uint32_t rgb, uint8_t alpha) {
    const uint32_t r = (rgb >> 16) & 0xFFu;
    const uint32_t g = (rgb >> 8) & 0xFFu;
    const uint32_t b = rgb & 0xFFu;
    return (static_cast<uint32_t>(alpha) << 24) | (b << 16) | (g << 8) | r;
}

float RelativeLuminanceRgb(uint32_t rgb) {
    const float r = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(rgb & 0xFFu) / 255.0f;
    return ComputeLuminance(r, g, b);
}

float RelativeLuminanceWeaselColor(uint32_t abgr) {
    const float r = static_cast<float>(abgr & 0xFFu) / 255.0f;
    const float g = static_cast<float>((abgr >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>((abgr >> 16) & 0xFFu) / 255.0f;
    return ComputeLuminance(r, g, b);
}

uint32_t ResolveSubTextWeaselColor(uint32_t configured_rgb,
                                     uint32_t background_abgr,
                                     bool is_highlighted) {
    const uint8_t bg_alpha = static_cast<uint8_t>((background_abgr >> 24) & 0xFFu);
    if (bg_alpha == 0) {
        return RgbToWeaselColor(configured_rgb, 0xFF);
    }

    const float bg_lum = RelativeLuminanceWeaselColor(background_abgr);
    const float fg_lum = RelativeLuminanceRgb(configured_rgb);

    if (bg_lum < 0.35f) {
        // Dark candidate background or dark highlight bar: brighten for crisp readability.
        if (fg_lum < 0.45f) {
            return is_highlighted
                ? RgbToWeaselColor(0xE5E7EB, 0xFF)
                : RgbToWeaselColor(0x9CA3AF, 0xFF);
        }
    } else if (std::fabs(bg_lum - fg_lum) < 0.12f) {
        return is_highlighted
            ? RgbToWeaselColor(0x1F2937, 0xFF)
            : RgbToWeaselColor(0x4B5563, 0xFF);
    }

    return RgbToWeaselColor(configured_rgb, 0xFF);
}

uint32_t ResolveBadgeWeaselColor(uint32_t configured_rgb,
                                   uint32_t panel_back_abgr) {
    return ResolveSubTextWeaselColor(configured_rgb, panel_back_abgr, false);
}

size_t CountUtf16CodePoints(const std::wstring& text) {
    size_t count = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (ch >= 0xD800 && ch <= 0xDBFF && (i + 1) < text.size()) {
            const wchar_t lo = text[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                ++i;
            }
        }
        ++count;
    }
    return count;
}

HRESULT CreateSubTextFormat(IDWriteFactory2* dwrite_factory,
                            const std::wstring& primary_font_face,
                            int main_font_point,
                            float dpi_scale_font_point,
                            float sub_font_scale,
                            IDWriteTextFormat1** out_format,
                            IDWriteInlineObject** out_ellipsis_sign) {
    if (!dwrite_factory || !out_format) {
        return E_INVALIDARG;
    }
    *out_format = nullptr;
    if (out_ellipsis_sign) {
        *out_ellipsis_sign = nullptr;
    }

    const float clamped_scale = (std::max)(0.4f, (std::min)(1.2f, sub_font_scale));
    const float base_pt = static_cast<float>((std::max)(8, main_font_point));
    const float font_size_px = (std::max)(8.0f, base_pt * clamped_scale * dpi_scale_font_point);

    Microsoft::WRL::ComPtr<IDWriteTextFormat> base_fmt;
    HRESULT hr = dwrite_factory->CreateTextFormat(
        L"_BimeMultiScript_",
        nullptr,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        font_size_px,
        L"",
        base_fmt.GetAddressOf());
    if (FAILED(hr) || !base_fmt) {
        return hr;
    }

    Microsoft::WRL::ComPtr<IDWriteTextFormat1> fmt1;
    hr = base_fmt.As(&fmt1);
    if (FAILED(hr) || !fmt1) {
        return hr;
    }

    fmt1->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    fmt1->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    fmt1->SetFlowDirection(DWRITE_FLOW_DIRECTION_TOP_TO_BOTTOM);
    fmt1->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt1->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

    Microsoft::WRL::ComPtr<IDWriteFontFallback> fallback;
    if (SUCCEEDED(CreateMultiScriptFallback(dwrite_factory, primary_font_face, fallback.GetAddressOf())) &&
        fallback) {
        fmt1->SetFontFallback(fallback.Get());
    }

    if (out_ellipsis_sign) {
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite_factory->CreateEllipsisTrimmingSign(fmt1.Get(), ellipsis.GetAddressOf())) &&
            ellipsis) {
            DWRITE_TRIMMING trimming{};
            trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
            trimming.delimiter = 0;
            trimming.delimiterCount = 0;
            fmt1->SetTrimming(&trimming, ellipsis.Get());
            *out_ellipsis_sign = ellipsis.Detach();
        }
    }

    *out_format = fmt1.Detach();
    return S_OK;
}

SubTextMetrics MeasureSubText(IDWriteFactory2* dwrite_factory,
                              IDWriteTextFormat1* sub_format,
                              IDWriteInlineObject* ellipsis_sign,
                              const std::wstring& candidate,
                              const std::wstring& sub_text,
                              size_t candidate_index,
                              const BilingualUIConfig& config,
                              float dpi_scale_layout) {
    SubTextMetrics m;
    if (!dwrite_factory || !sub_format || sub_text.empty()) {
        return m;
    }

    const uint32_t base_limit =
        (candidate_index == 0 && CountUtf16CodePoints(candidate) >= config.long_sentence_chars)
            ? config.long_sentence_sub_width_px
            : config.max_sub_width_px;
    const float limit_px = (std::max)(
        16.0f,
        static_cast<float>(base_limit) * (std::max)(0.5f, dpi_scale_layout));

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    HRESULT hr = dwrite_factory->CreateTextLayout(
        sub_text.c_str(),
        static_cast<UINT32>(sub_text.size()),
        sub_format,
        limit_px,
        1024.0f,
        layout.GetAddressOf());
    if (FAILED(hr) || !layout) {
        return m;
    }

    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (ellipsis_sign) {
        DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        layout->SetTrimming(&trimming, ellipsis_sign);
    }

    DWRITE_TEXT_METRICS tm{};
    if (FAILED(layout->GetMetrics(&tm))) {
        return m;
    }

    const int max_w = static_cast<int>(std::ceil(limit_px));
    int w = static_cast<int>(std::ceil(tm.widthIncludingTrailingWhitespace));
    if (w > max_w) {
        w = max_w;
    }
    const int h = (std::max)(1, static_cast<int>(std::ceil(tm.height)));

    m.width = w;
    m.height = h;
    m.max_width_px = max_w;
    m.has_text = true;
    return m;
}

SIZE MeasureLanguageBadge(IDWriteFactory2* dwrite_factory,
                          IDWriteTextFormat1* badge_format,
                          const std::wstring& badge_text) {
    SIZE sz{0, 0};
    if (!dwrite_factory || !badge_format || badge_text.empty()) {
        return sz;
    }

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_factory->CreateTextLayout(
            badge_text.c_str(),
            static_cast<UINT32>(badge_text.size()),
            badge_format,
            1024.0f,
            256.0f,
            layout.GetAddressOf())) ||
        !layout) {
        return sz;
    }
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    DWRITE_TEXT_METRICS tm{};
    if (SUCCEEDED(layout->GetMetrics(&tm))) {
        sz.cx = static_cast<LONG>(std::ceil(tm.widthIncludingTrailingWhitespace)) + 10;
        sz.cy = static_cast<LONG>(std::ceil(tm.height)) + 2;
    }
    return sz;
}

int ComputeSubLineGap(float dpi_scale_layout) {
    return (std::max)(2, static_cast<int>(std::lround(2.0f * dpi_scale_layout)));
}

RECT ComputeBadgeRect(int content_width,
                      int real_margin_x,
                      int row0_top,
                      int row0_bottom,
                      int prepage_left,
                      int status_icon_left,
                      bool has_page_buttons,
                      bool has_status_icon,
                      SIZE badge_size,
                      int badge_gap) {
    RECT rc{0, 0, 0, 0};
    if (badge_size.cx <= 0 || badge_size.cy <= 0) {
        return rc;
    }

    int right_edge = content_width - real_margin_x;
    if (has_page_buttons && prepage_left > 0) {
        right_edge = (std::min)(right_edge, prepage_left - badge_gap);
    }
    if (has_status_icon && status_icon_left > 0) {
        right_edge = (std::min)(right_edge, status_icon_left - badge_gap);
    }

    const int left_edge = right_edge - badge_size.cx;
    const int row0_mid = (row0_top + row0_bottom) / 2;
    const int top_edge = (row0_bottom > row0_top)
        ? (row0_mid - badge_size.cy / 2)
        : row0_top;

    rc.left = left_edge;
    rc.top = top_edge;
    rc.right = right_edge;
    rc.bottom = top_edge + badge_size.cy;
    return rc;
}

void DrawSubTexts(ID2D1RenderTarget* rt,
                  IDWriteFactory2* dwrite_factory,
                  IDWriteTextFormat1* sub_format,
                  IDWriteInlineObject* ellipsis_sign,
                  const BilingualUIState& ui_state,
                  const std::vector<std::wstring>& candidates,
                  const std::vector<RECT>& sub_rects,
                  const std::vector<int>& sub_limit_widths,
                  int highlighted_index,
                  uint32_t normal_back_abgr,
                  uint32_t hilited_back_abgr,
                  ID2D1SolidColorBrush* brush) {
    if (!rt || !dwrite_factory || !sub_format || !brush) {
        return;
    }

    const size_t n = (std::min)(ui_state.sub_texts.size(), sub_rects.size());
    for (size_t i = 0; i < n; ++i) {
        const std::wstring& text = ui_state.sub_texts[i];
        const RECT& rc = sub_rects[i];
        if (text.empty() || rc.right <= rc.left || rc.bottom <= rc.top) {
            continue;
        }

        const bool is_hilited = (static_cast<int>(i) == highlighted_index);
        const uint32_t cfg_rgb = is_hilited
            ? ui_state.config.sub_text_highlight_color_rgb
            : ui_state.config.sub_text_color_rgb;
        const uint32_t bg_abgr = is_hilited ? hilited_back_abgr : normal_back_abgr;
        const uint32_t color_abgr = ResolveSubTextWeaselColor(cfg_rgb, bg_abgr, is_hilited);

        const float max_w = (i < sub_limit_widths.size() && sub_limit_widths[i] > 0)
            ? static_cast<float>(sub_limit_widths[i])
            : static_cast<float>(rc.right - rc.left);
        const float max_h = static_cast<float>(rc.bottom - rc.top);

        (void)candidates;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        if (FAILED(dwrite_factory->CreateTextLayout(
                text.c_str(),
                static_cast<UINT32>(text.size()),
                sub_format,
                max_w,
                max_h,
                layout.GetAddressOf())) ||
            !layout) {
            continue;
        }

        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (ellipsis_sign) {
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            layout->SetTrimming(&trimming, ellipsis_sign);
        }

        brush->SetColor(WeaselColorToD2DColorF(color_abgr));
        rt->DrawTextLayout(
            D2D1::Point2F(static_cast<float>(rc.left), static_cast<float>(rc.top)),
            layout.Get(),
            brush,
            D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void DrawLanguageBadge(ID2D1RenderTarget* rt,
                       IDWriteFactory2* dwrite_factory,
                       IDWriteTextFormat1* badge_format,
                       const std::wstring& badge_text,
                       const RECT& badge_rect,
                       uint32_t weasel_color_abgr,
                       ID2D1SolidColorBrush* brush) {
    if (!rt || !dwrite_factory || !badge_format || !brush || badge_text.empty() ||
        badge_rect.right <= badge_rect.left || badge_rect.bottom <= badge_rect.top) {
        return;
    }

    const float bw = static_cast<float>(badge_rect.right - badge_rect.left);
    const float bh = static_cast<float>(badge_rect.bottom - badge_rect.top);

    // Subtle light-futuristic HUD pill for the active language badge ([EN]/[JA]/[KO]/[FR]).
    D2D1_ROUNDED_RECT pill{
        D2D1::RectF(static_cast<float>(badge_rect.left) + 0.5f,
                    static_cast<float>(badge_rect.top) + 0.5f,
                    static_cast<float>(badge_rect.right) - 0.5f,
                    static_cast<float>(badge_rect.bottom) - 0.5f),
        5.0f, 5.0f};
    brush->SetColor(D2D1::ColorF(0.055f, 0.647f, 0.914f, 0.11f));
    rt->FillRoundedRectangle(pill, brush);
    brush->SetColor(D2D1::ColorF(0.220f, 0.741f, 0.973f, 0.48f));
    rt->DrawRoundedRectangle(pill, brush, 1.0f);

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_factory->CreateTextLayout(
            badge_text.c_str(),
            static_cast<UINT32>(badge_text.size()),
            badge_format,
            (std::max)(1.0f, bw - 8.0f),
            (std::max)(1.0f, bh),
            layout.GetAddressOf())) ||
        !layout) {
        return;
    }
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    brush->SetColor(WeaselColorToD2DColorF(weasel_color_abgr));
    rt->DrawTextLayout(
        D2D1::Point2F(static_cast<float>(badge_rect.left) + 4.0f,
                      static_cast<float>(badge_rect.top)),
        layout.Get(),
        brush,
        D2D1_DRAW_TEXT_OPTIONS_NONE);
}

}  // namespace bime
